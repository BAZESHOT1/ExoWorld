# Stage 5.7 PERFORMANCE OPTIMIZATION — Agent OPT-VEG (grass / shrubs / trees / rocks)

Scope: rendering flags and CPU update cost of the vegetation / Black Alder / loose-rock visual layers.
Owned files touched (nothing outside this list was modified):

| File | What changed |
|---|---|
| `Source/ExoWorld/Vegetation/ExoVegPerf.h` (new) | Header-only `ExoVegPerf` helpers: `ResolveAuto(cvarValue, {Low,Medium,High,Ultra})`, `GetQualityPresetIndex()` (from `UExoWorldSettings::Quality` CDO, kept in sync by `UExoQualitySubsystem::ApplyPreset()`; Medium fallback — no hard dependency on the quality subsystem), `PresetName()`. |
| `Source/ExoWorld/Vegetation/ExoVegetationWorldActor.h/.cpp` | Grass/shrub HISM: Static mobility (root + HISM), shrub shadow casting off by default (`Exo.Veg.ShrubShadows`), shrubs removed from Lumen cards / distance field / ray tracing, WPO velocity output off (`Exo.Veg.WPO.Velocity`), WPO disable distance (`Exo.Veg.WPO.CullCm`), cull-distance multiplier (`Exo.Veg.CullScale`), live cvar polling (`ApplyPerfSettings/ApplyPerfToComponent/ApplyCullDistances`, ~line 892–1033), spawn-in growth start-scale band now uses the cull-scaled far distance. |
| `Source/ExoWorld/Trees/ExoTreeWorldActor.h/.cpp` | Standing Black Alder HISM: tree shadows KEPT (`CastShadow=true`, `bCastDynamicShadow=true`), `bVisibleInRayTracing=false`, WPO disable distance (`Exo.Tree.WPO.CullCm`, auto 60/85/110/130 m), WPO velocity output off (`Exo.Tree.WPO.Velocity`, default 0), cull-distance multiplier (`Exo.Tree.CullScale`), live cvar polling (~line 21–151, 169–201, 567). Harvest/growth/collider/streaming code untouched. |
| `Source/ExoWorld/Trees/ExoAlderActor.cpp` | Render flags only (lines 110–116): felled/modified tree mesh gets the same `bAffectDistanceFieldLighting=false`, `bAffectDynamicIndirectLighting=false`, `bVisibleInRayTracing=false` as the standing-tree HISM. Shadow stays on. |
| `Source/ExoWorld/Rocks/ExoLooseRockWorldActor.h/.cpp` | Loose-rock ISM: Static mobility (root + ISM), pebbles cast no dynamic shadow by default (`Exo.Rock.Shadows`, default 0), `bAffectDistanceFieldLighting=false`, `bAffectDynamicIndirectLighting=false`, `bVisibleInRayTracing=false`, `SetReceivesDecals(false)`, `bUseAsOccluder=false`; hover highlight shell same flags + `bVisibleInRayTracing=false`; cvar polled in `AdvanceSpawnAnimation` before its idle early-out (`RefreshPerfSettings`, line 127). |
| `Source/ExoWorld/Vegetation/ExoWindSubsystem.h/.cpp` | MPC push dedup (`bHasLastMPCPush` …) + Frostscape `MPC_GlobalWind` bridge throttled to 0.5 s / change-only (`NextFrostscapePushRealTime`, `LastFrostscapeDir/Speed`). No model / cvar / output change for live wind. |
| `Docs/STAGE_5_7_OPT_VEG.md` | This report. |

Not modified: `ExoVegetationSubsystem.*`, `ExoTreeSubsystem.*`, `ExoLooseRockSubsystem.cpp` (audited — see §5; no per-frame O(instances) work found that needed a change), `ExoQualitySubsystem.*`, `ExoUISubsystem.*`, any material/mesh asset, any save / harvest / growth / networking logic.

---

## 1. Engine facts these optimizations rely on (UE 5.9 source checked)

* **Velocity pass** (`PrimitiveSceneProxy.h` ~926–930, `VelocityRendering.cpp` ~900–935):
  `AlwaysHasVelocity() = bAlwaysHasVelocity || pixelAnim || (bHasWorldPositionOffsetVelocity && EvaluateWPO) || temporalResponsiveness || motionVectorWO`.
  `bHasWorldPositionOffsetVelocity` is set true only when `InProxyDesc.SupportsWorldPositionOffsetVelocity() && ... bAnyMaterialHasWorldPositionOffset` (PrimitiveSceneProxy.cpp ~624). `UStaticMeshComponent::SupportsWorldPositionOffsetVelocity()` returns `bWorldPositionOffsetWritesVelocity` (StaticMeshComponent.h ~699). Setting it to **false before `RegisterComponent()`** (or rebuilding the proxy) removes the primitive from the velocity pass whenever the primitive transform is static-position (`PrimitiveHasVelocityForFrame` returns false for a non-`AlwaysHasVelocity` primitive whose component transform did not move).
  `HasDynamicTransform() = IsMovable() || ...` → **Static mobility** also removes the dynamic-transform relevance (`DrawsVelocity()`).
* **WPO disable distance** (`UStaticMeshComponent::WorldPositionOffsetDisableDistance`, `SetWorldPositionOffsetDisableDistance`): baked into the proxy (`StaticMeshSceneProxyDesc.cpp:58`, `FStaticMeshSceneProxy::GetInstanceWorldPositionOffsetDisableDistance`). It is consumed as `InstanceWPODisableDistanceSquared` in `LocalVertexFactory.ush` (~770: skips WPO vertex evaluation past the distance in every pass that uses the vertex factory — base pass, shadow depth, velocity) and in `VirtualShadowMapPageCacheCommon.ush` (`VirtualShadowMapIsWPOAllowed`: VSM clipmap levels beyond the threshold no longer invalidate cached pages for WPO).
  **Important:** for non-Nanite / ISM proxies the runtime setter `FPrimitiveSceneProxy::SetWorldPositionOffsetDisableDistance_GameThread` is the empty base implementation (only Nanite and skeletal proxies override it). Therefore the value is set on the component **before `RegisterComponent()`**, and when a cvar change requires a new value the code calls `MarkRenderStateDirty()` once to rebuild the proxy (same for `bWorldPositionOffsetWritesVelocity`).
* **Per-primitive shadow cull distance does not exist** in UE 5.9 (no `ShadowCullDistance` on `UPrimitiveComponent`/`FPrimitiveSceneProxy`). Tree shadows therefore stay enabled on the single per-variant HISM; distant tree shadow pages are made cacheable through the WPO disable distance instead (above).
* **HISM Static mobility with runtime instance changes** is already proven in this project by `AExoTreeWorldActor` (Static root + Static HISM, runtime `AddInstances`/`RemoveInstance`/`ClearInstances`/`BatchUpdateInstancesTransforms(..., bTeleport=true)`), and `MakeInstanceDataFlags` only forbids `PerInstancePrevTransform` data on Static (not used: all updates pass `bTeleport=true`).

## 2. Changes in detail

### 2.1 Grass / shrubs — `AExoVegetationWorldActor` (`ExoVegetationWorldActor.cpp`)

Before: `SetMobility(Movable)`; `SetCastShadow(!bGrass)`; `bCastDynamicShadow = !bGrass`; `bAffectDistanceFieldLighting = !bGrass`; `bVisibleInRayTracing = !bGrass`; `bAffectDynamicIndirectLighting = !bGrass`; default `bWorldPositionOffsetWritesVelocity = true`; no WPO disable distance.

Now (lines 620–711):
* Root and HISM **Static** mobility (line 118, 638).
* Grass: `CastShadow=false`, `bCastDynamicShadow=false`, DF/DIIL/RayTracing false (unchanged).
* Shrubs: `CastShadow = bCastDynamicShadow = (Exo.Veg.ShrubShadows resolves to 1)` — **off by default**; `bAffectDistanceFieldLighting=false`, `bAffectDynamicIndirectLighting=false` (Lumen surface-cache cards), `bVisibleInRayTracing=false` — **always** (previously all true for shrubs).
* `bWorldPositionOffsetWritesVelocity = (Exo.Veg.WPO.Velocity != 0)` (default 0), set before `RegisterComponent()`.
* `WorldPositionOffsetDisableDistance = ResolveWPODisableDistanceCm(EndCull)` set before `RegisterComponent()`; near (wind) AND far ring components get it (the far ring uses the static `MI_LF_*_Far` with a fixed-zero WPO graph — disabling the WPO evaluation past the distance still removes that vertex work).
* `ApplyCullDistances` multiplies every cull distance by `Exo.Veg.CullScale` (default 1.0 → identical distances) and keeps the detail/far ring hand-over rule (far ring starts at 88 % of the detailed end).
* `ApplyPerfSettings(bForce)` is called on component creation (`EnsureComponent`, line 626), from `SetLodDistances` (line 889, re-applies everything) and polled once per frame in `AdvanceSpawnAnimation` (line 1122). It reads 4 cvars, compares with the cached values and is a pure no-op while nothing changed. On a live change it logs `ExoVegPerf: shrubShadows=… wpoDisableCm=… wpoWritesVelocity=… cullScale=… (auto resolved from <preset> preset) | N HISM component(s) updated.`
* `ComputeSpawnStartScale` now uses `FarCull * CullScale` so the spawn-in growth band follows the cull scale.

WPO disable distance rule: `clamp(Exo.Veg.WPO.CullCm, 50, 92 % of the component's own end cull)`. Because the near (wind) ring only lives up to the **detailed** cull distance (Medium grass 16 m, shrub 36 m; High 19 / 42 m), the effective WPO range on the near ring is min(cvar, 92 % of detailed cull) — the last ~8 % of the ring turns static, the onset is one-frame and only visible on close inspection. The far ring (which has zero WPO offset anyway) skips its WPO graph beyond the cvar distance.

### 2.2 Trees — `AExoTreeWorldActor` (`ExoTreeWorldActor.cpp`)

* Shadows stay on (`SetCastShadow(true)`, default `bCastDynamicShadow=true`) — tree canopy shadows are unchanged.
* `bVisibleInRayTracing = false` (new; DF/DIIL were already false).
* `WorldPositionOffsetDisableDistance` = `clamp(Exo.Tree.WPO.CullCm, 100, 92 % of (FarCullCm + 1500) * Exo.Tree.CullScale)` — auto **85 m (Medium)**, 110 m (High), 60 m (Low), 130 m (Ultra). Inside that range the calm alder sway (MPC_GlobalFoliageActor, Speed 0.03–0.07) is evaluated exactly as before; beyond it trees are static and their VSM shadow pages can be cached per clipmap level → less `RenderVirtualShadowMaps(Non-Nanite)` work while moving.
* `bWorldPositionOffsetWritesVelocity = (Exo.Tree.WPO.Velocity != 0)`, default **0** → tree HISM (already Static) leaves the velocity pass.
* `Exo.Tree.CullScale` multiplies the tree cull distance (`FarCullCm + 1500`), default 1.0 = unchanged.
* Same live-poll pattern in `AdvanceSpawnAnimation` (line 567) with log `ExoTreePerf: …`.

### 2.3 Loose rocks — `AExoLooseRockWorldActor` (`ExoLooseRockWorldActor.cpp`)

All 5 loose-rock variants are 10–18 cm pebbles (`GRockVariantHeightCm`): `SetCastShadow(false)` + `bCastDynamicShadow=false` by default (`Exo.Rock.Shadows`, default 0, `-1` auto = off for every preset), `bAffectDistanceFieldLighting=false` (was already), `bAffectDynamicIndirectLighting=false` (was already), `bVisibleInRayTracing=false` (new), `SetReceivesDecals(false)` (was true), `bUseAsOccluder=false`. Static mobility (root + ISM). Highlight shell: same flags + `bVisibleInRayTracing=false`.
There are no large boulders in this actor; if one is added later it should keep `CastShadow=true`.

### 2.4 Wind subsystem CPU (`ExoWindSubsystem.cpp`)

* Before: every tick `Tick → ComputeState → PushToMaterialParameterCollection` wrote 7 parameters to `MPC_ExoWind` **and** 5 parameters to the optional Frostscape `MPC_GlobalWind`, every frame, even when wind was frozen (`Exo.Wind.Enable 0`, "Animations" off) or overridden to a constant (`ExoWind <dir> <strength>`).
* Now: MPC writes are skipped when every value the materials read is unchanged. While wind is disabled the material `WindTime` clock is held at the last pushed value, so a frozen forest + still player = **zero MPC writes per frame**; it resumes the moment the player moves, a cvar changes or wind is re-enabled. Live wind changes every frame and pushes exactly as before (identical values, identical order, identical behaviour; `bParametersVerified` still latches only on a fully successful push).
* Frostscape bridge (already pinned to Strength 0 / fixed Noise / Tiling, Speed 0.02–0.05): at most one push every 0.5 s and only when direction or speed moved past epsilon (was 5 `SetScalarParameterValue` calls every frame).
* Light Foliage wind MIDs were already throttled to 20 Hz in Stage 4; the SpeedTree wind source was already change-only. No change there.
* `UExoWindSubsystem::Tick` still runs `ComputeState` every frame (a handful of sin/tanh, < 2 µs) because the deterministic wind model must stay frame-exact.

### 2.5 CPU audit of the other owned files (no code change needed)

* `UVegetationSubsystem::Tick`: flood sweep throttled to 0.05 s with a per-tick plant/chunk budget, early-out for dry worlds; grass regen works off a pending queue; `WorldActor->AdvanceSpawnAnimation` only touches components whose `Growing` list is non-empty (plus the new 4-cvar poll). No per-frame loop over instances.
* `AExoVegetationWorldActor::AdvanceSpawnAnimation`: skipped components with no growing instances before and after; budgeted 8000 instances / 1.2 ms.
* `UExoTreeSubsystem::Tick`: wind MPC push already throttled to 10 Hz; streaming chunk build budgeted (3 / tick); collider refresh 0.2 s; `AExoTreeWorldActor::AdvanceSpawnAnimation` loops 20 variants with empty-list early-out, budgeted 1500 trees / 0.8 ms.
* `UExoLooseRockSubsystem::Tick`: streaming only when the focus chunk changes, chunk build budgeted; highlight safety check only when a rock is highlighted; `AExoLooseRockWorldActor::AdvanceSpawnAnimation` returns immediately when `Growing` is empty (now after the 1-cvar poll).
* Nothing in these paths does per-frame O(instances) work while the world is static. CPU game thread was already 3.4–6.3 ms and not the bottleneck.

## 3. New cvars

All cvars are `ECVF_Default` and re-polled live (no restart): change via console (`Exo.Veg.ShrubShadows 1`) or add to the `UExoQualitySubsystem` preset tables.

| Cvar | Default | Meaning |
|---|---|---|
| `Exo.Veg.ShrubShadows` (int) | `-1` (auto) | 1 = shrubs cast dynamic VSM shadows; 0 = off. Auto table: Low 0, **Medium 0**, High 0, Ultra 1. Grass never casts shadows. |
| `Exo.Veg.WPO.CullCm` (float, cm) | `-1` (auto) | Camera distance beyond which grass/shrub WPO (wind) is disabled; 0 = never disable. Auto: Low 1700, **Medium 2600**, High 3400, Ultra 4200. Clamped to 92 % of the component's own end cull (near ring: 92 % of the detailed cull; far ring: cvar). |
| `Exo.Veg.WPO.Velocity` (int) | `0` | 1 = grass/shrub WPO writes velocity (old behaviour / velocity pass); 0 = no WPO velocity → grass + shrubs skip `RenderVelocities`. |
| `Exo.Veg.CullScale` (float) | `1.0` | Multiplier on all grass/shrub HISM cull distances (clamped 0.25–2.0). 1.0 = current per-quality distances. |
| `Exo.Tree.WPO.CullCm` (float, cm) | `-1` (auto) | Camera distance beyond which tree wind WPO is disabled & VSM pages become cacheable; 0 = never. Auto: Low 6000, **Medium 8500**, High 11000, Ultra 13000. Clamped to 92 % of the tree cull. |
| `Exo.Tree.WPO.Velocity` (int) | `0` | 1 = tree WPO writes velocity (trees in velocity pass); 0 = trees skip `RenderVelocities`. |
| `Exo.Tree.CullScale` (float) | `1.0` | Multiplier on tree HISM cull distance (`FarCullCm + 1500`), clamped 0.25–2.0. |
| `Exo.Rock.Shadows` (int) | `0` | 1 = loose-rock pebbles cast dynamic shadows; 0 = off; `-1` = auto (0 for all presets). |

Auto resolution (`Vegetation/ExoVegPerf.h`): an explicit value ≥ 0 always wins; a negative value resolves through `{Low, Medium, High, Ultra}` using `UExoWorldSettings::Quality` (CDO), which `UExoQualitySubsystem::ApplyPreset()` updates before applying cvars — so without any preset-table edits Medium resolves to the measured configuration and `ExoQuality high/ultra` switches the auto values live on the next frame.

### Recommended preset values for the integrator / OPT-CONFIG

| Cvar | Low | Medium | High | Ultra | Note |
|---|---|---|---|---|---|
| `Exo.Veg.ShrubShadows` | 0 | 0 | 0 | 1 | = built-in auto table; High may also use 1 if shrub shadows are missed (costs VSM pages). |
| `Exo.Veg.WPO.CullCm` | 1700 | 2600 | 3400 | 4200 | = auto table. 0 restores wind on the whole near ring. |
| `Exo.Veg.WPO.Velocity` | 0 | 0 | 0 | 0 | set 1 only if TAA/TSR foliage ghosting is judged too strong on Ultra. |
| `Exo.Veg.CullScale` | 1.0 (0.85 optional) | 1.0 | 1.0 | 1.0 | 0.85 on Medium ≈ grass 32 m / shrub 81 m end cull if more GPU headroom is needed. |
| `Exo.Tree.WPO.CullCm` | 6000 | 8500 | 11000 | 13000 | = auto table. |
| `Exo.Tree.WPO.Velocity` | 0 | 0 | 0 | 0 | 1 only if canopy temporal ghosting is visible. |
| `Exo.Tree.CullScale` | 1.0 | 1.0 | 1.0 | 1.0 | trees are gameplay-relevant; keep 1.0. |
| `Exo.Rock.Shadows` | 0 | 0 | 0 | 0 | pebbles; 1 only for a deliberate Ultra shadow showcase. |

Note: the preset tables are re-stated in full for every preset, so if these cvars are added there they must carry explicit values in all four tables (otherwise a value set for High would stick for Medium after a live `ExoQuality` switch — the same rule as every other preset cvar).

## 4. Expected GPU savings (estimates — see §7 for what is unverified)

| Pass (baseline, Medium 1080p) | What changed | Expected effect |
|---|---|---|
| `RenderVelocities(Opaque)` 1.41 ms | Grass + shrubs (near WPO ring **and** the far ring, which used a WPO material and Movable mobility → `AlwaysHasVelocity` every frame) and all tree HISM (Static, but WPO velocity → `AlwaysHasVelocity`) no longer draw into the velocity pass. | Largest single win of this batch: alpha-masked, WPO-heavy foliage was a large share of the velocity pass. Estimated **0.5–1.1 ms** (to be measured). |
| `RenderVirtualShadowMaps(Non-Nanite)` 1.77 ms / ShadowDepths 2.00 ms | Shrub HISM no longer shadow casters (thousands of small instances out of VSM pages); loose-rock pebbles out of VSM; far trees (> 85 m Medium) have WPO disabled so distant VSM clipmap pages become cacheable (`VirtualShadowMapIsWPOAllowed`) and stop re-rendering for wind each frame. Terrain chunks, trees and the sun shadow are untouched. | Estimated **0.2–0.6 ms** (shrub share depends on how many shrub instances were in the shadowed view; the tree-page caching part grows with movement). |
| BasePass 0.88 ms / RasterPasses 1.67 ms | Far-ring grass/shrubs beyond `Exo.Veg.WPO.CullCm` and trees beyond `Exo.Tree.WPO.CullCm` skip the WPO vertex-shader branch (`LocalVertexFactory.ush`); far ring WPO offset was already zero. Static mobility also keeps the HISM proxies in the persistent/static GPUScene path. | Estimated **0.05–0.2 ms** base pass. |
| Lumen scene / surface cards / DF / ray tracing | Shrubs (thousands of instances) no longer affect DF, dynamic indirect lighting (Lumen surface cache cards) or ray tracing; rocks already had DF/DIIL off and now also have decals/RT off; felled modified trees (`AExoAlderActor`) now match the standing-tree flags. | Removes shrub card captures / DF updates (mostly on world load / when cards refresh; small steady-state GPU + memory). |
| CPU (game thread) | Wind MPC writes skipped while frozen/unchanged (was 12 `SetScalar/VectorParameterValue` per frame), Frostscape bridge ≤ 2 pushes/s, per-frame cvar polls are 4 cvar reads + compares in the veg actor and 1 in the rock actor, 3 in the tree actor. | Small (< 0.05 ms typical); noticeable only in "Animations off" / frozen wind. |

## 5. What to A/B (integrator, windowed, ~1 run each — live cvars, no restart)

1. **Velocity pass**: `stat gpu` / GPU profile with defaults vs `Exo.Veg.WPO.Velocity 1` + `Exo.Tree.WPO.Velocity 1` (old behaviour). Expected delta concentrated in `RenderVelocities (Opaque)`. Visually compare TAA/TSR on grass and canopy in a gust (`ExoWind 0.9`): look for ghosting/smearing around swaying grass/trees.
2. **Shrub shadows**: `Exo.Veg.ShrubShadows 0` (default) vs `1` → `ShadowDepths` / `RenderVirtualShadowMaps(Non-Nanite)`; check the meadow/forest-edge ground under shrubs still reads correctly (tree shadows and sunlight dominate).
3. **WPO cull distances**: `Exo.Veg.WPO.CullCm 0` / `Exo.Tree.WPO.CullCm 0` vs defaults vs `4000` / `12000` → base pass + VSM cache behaviour; walk forward and watch for a sway pop at the ring edge (detail ring ends: grass 16 m Medium, shrub 36 m Medium, trees 85 m Medium).
4. **Cull scale**: `Exo.Veg.CullScale 0.85` on Medium if more headroom is needed.
5. **Wind CPU**: with `Exo.Wind.Enable 0` (Settings → Graphics → Animations off) the MPC push is fully idle while standing still; verify grass/trees are static and re-enabling resumes motion.
6. Sanity: full look check at Medium and High (meadow, forest edge, felled tree, picked/hovered loose rock, spawn-in growth streaming, `Exo.Veg.Regrow 1` / `Exo.Tree.Regrow 1` / `Exo.Rock.Regrow 1`).

## 6. Console / log checks

* On a live cvar or preset change: `LogExoWorld: ExoVegPerf: shrubShadows=0 wpoDisableCm=2600 wpoWritesVelocity=0 cullScale=1.00 (auto resolved from Medium preset) | N HISM component(s) updated.`, `ExoTreePerf: wpoDisableCm=8500 wpoWritesVelocity=0 cullScale=1.00 …`, `ExoRockPerf: rockShadows=0 …`.
* `ExoQuality.Report` / `Exo.Wind.Enable` unchanged; `ExoWind` command unchanged (override still pushes immediately because the override changes the dedup key).

## 7. Limitations / unverified runtime aspects

* **No windowed run was done by this agent** (integrator's GPU batch was running): GPU savings, the visual effect of the missing WPO motion vectors (TAA on Medium/High, TSR on High/Ultra), the sway cut at the WPO disable distance, and the loss of shrub shadows / pebble shadows are **unverified at runtime** — everything runtime-visible must be confirmed by the A/B in §5.
* Static mobility of the grass/shrub HISM and loose-rock ISM is new for these two actors (the tree HISM already used it). It relies on the same engine path (per-instance data updates independent of component mobility, `bTeleport=true`); not yet exercised in a running game world.
* `WorldPositionOffsetDisableDistance` is baked when the proxy is built for non-Nanite/ISM proxies; the code rebuilds the proxy on cvar change. If a future engine version starts applying it at runtime for ISM proxies, the rebuild is merely redundant.
* WPO disable distance on the near grass/shrub ring is clamped to 92 % of the **detailed** cull, so the auto values 2600/3400/4200 cm only act in full on the far ring and on shrubs (Medium shrub detail 36 m > 26 m); grass detail rings (16/19/24 m) turn static for their last 8 %. If the integrator wants wind on the whole near ring, set `Exo.Veg.WPO.CullCm 0` (gives up the WPO-graph saving, velocity-pass saving is unaffected).
* Tree shadows for distant trees are still cast; they are only made cacheable via WPO disable distance. Splitting the tree HISM into a near ring (shadows) and a far ring (no shadow) would need a new actor layout and was out of scope.
* `Exo.Alder` felled/modified trees now do not affect Lumen cards / DF (consistent with the standing tree HISM, which already had those flags off); no visual regression expected, not checked in a scene capture by this agent.
* Frostscape `MPC_GlobalWind` bridge now refreshes at ≤ 2 Hz; the pack wind is pinned frozen (Strength 0) since Stage 4, so no visible change is expected.
* Selftests: this batch adds no new selftests (no pure logic was added that isn't already covered; the existing 614+ checks do not build world actors). See §8 for the run result.

## 8. Build / selftest status

* Editor build (`Build.bat ExoWorldEditor Win64 Development -WaitMutex -FromMsBuild -NoHotReload`): **Succeeded** (transient failures seen during the session were another agent's in-flight `Construction/ExoGridMath.cpp` `std::fmod` compile error, fixed by that agent; the final build including all OPT-VEG edits linked `UnrealEditor-ExoWorld.dll`).
* Headless `ExoSelfTest` (`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash`, final run 23:03): **`=== Self-test finished: 621 checks, 0 failures ===`** (exit code 0). Earlier runs during the session showed only transient failures in **another agent's in-flight area** (`Stage 5.6 vehicle yaw` / `Stage 5 grid` PivotAboutCentre checks, `Construction/ExoVehiclePhysics.cpp` + `ExoGridMath.cpp` modified concurrently at 22:57–23:01, fixed by that agent before the final run) and one `Chunk delta load round-trip` caused by two concurrent selftest processes sharing `Saved/SelfTestWorlds` (gone on rerun). No failure touched Vegetation / Trees / Rocks / Wind code.
