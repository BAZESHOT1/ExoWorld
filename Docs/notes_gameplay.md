# ExoWorld — Gameplay, Character, HUD & Environment Notes (Stage 1)

Owner: Agent 6 (Character, Gameplay, HUD & World Environment).
Files covered: `Source/ExoWorld/Character/**`, `Source/ExoWorld/Gameplay/**`, `Source/ExoWorld/Rendering/**`.

World convention assumed throughout: **Unreal Z-up** — gravity along −Z, terrain height along Z, horizontal plane (X, Y), `GetTerrainHeightCm(FirstHorizontalCm, SecondHorizontalCm)` returning the Z height for world X / world Y. This matches the final `FExoWorldGenerator` (converted to Z-up with an internal heightfield frame), `UExoChunkSubsystem` streaming, `FExoGeologyModel` and `FExoStabilitySolver`.

---

## 1. Files and responsibilities

| File | Class | Responsibility |
| --- | --- | --- |
| `Character/ExoPlayerCharacter.h/.cpp` | `AExoPlayerCharacter : ACharacter` | First-person pawn: capsule/camera/headlamp/tool proxy, legacy input bindings, crouch/sprint, world-readiness freeze, out-of-world respawn, mining charge + `FExoDigOp` creation, HUD getters. |
| `Character/ExoPlayerController.h/.cpp` | `AExoPlayerController : APlayerController` | Networking RPC surface (`Server_RequestDig`, `Server_RequestWorldSync`, `Client_ReceiveDeltaBatch`, `Client_ReceiveSyncInfo`), `RequestDig`, client sync state machine, UI input (menu, debug, HUD, save, screenshot), toasts, ping/jitter, `Exo*` exec console commands. |
| `Character/ExoHUD.h/.cpp` | `AExoHUD : AHUD` | Canvas-drawn HUD: crosshair, mining bar, info panel, controls strip, toast, pause/menu overlay, debug overlays for all `EExoDebugView` values + legend. |
| `Gameplay/ExoGameMode.h/.cpp` | `AExoGameMode : AGameModeBase` | Default classes, seed/slot/reset config resolution (settings → URL options → command line), authority world bootstrap (spawns/initializes `AExoWorldManager`, ensures `AExoWorldEnvironment`), single tagged spawn `APlayerStart` facing a computed vista yaw. |
| `Rendering/ExoWorldEnvironment.h/.cpp` | `AExoWorldEnvironment : AActor` | Runtime-spawned outdoor lighting rig: Sun (`ADirectionalLight`), `ASkyAtmosphere`, real-time capture `ASkyLight`, `AExponentialHeightFog` with volumetric fog, unbound `APostProcessVolume`. `EnsureForWorld`, sun accessors, cosmetic time-of-day. |

The character never edits chunks or talks to the world manager directly: it reads material/collision through `UExoChunkSubsystem` queries and sends digs through `AExoPlayerController::RequestDig`. All world mutations flow through the controller so the same path works on standalone, listen host, dedicated server and remote clients.

---

## 2. Controls and input setup

Legacy input (`DefaultPlayerInputClass=/Script/Engine.PlayerInput`, `DefaultInputComponentClass=/Script/Engine.InputComponent`) is configured in `Config/DefaultInput.ini`. All bindings are made in C++ (`SetupPlayerInputComponent`) so no Blueprint assets are required.

| Key | Action / Axis (DefaultInput.ini) | Bound in | Behaviour |
| --- | --- | --- | --- |
| W / S | `MoveForward` | Character | Move along control yaw. |
| A / D | `MoveRight` | Character | Strafe. |
| Mouse X / Y | `Turn` / `LookUp` | Character | `AddControllerYawInput` / `AddControllerPitchInput`; pitch clamped to ±85°. |
| Space | `Jump` | Character | `Jump()` / `StopJumping()`. |
| Left Shift (hold) | `Sprint` | Character | 880 cm/s while standing (walk 560). |
| Left Ctrl (hold) | `Crouch` | Character | `Crouch()` / `UnCrouch()`. |
| C | `CrouchToggle` | Character | Toggles crouch; releasing Ctrl does not stand up while toggled. |
| Left Mouse (hold) | `Mine` | Character | Charge + dig the aimed chunk (see §5). |
| Q | `CycleTool` | Character | Cycles tools 0..3, resets the charge. |
| F | `ToggleHeadlamp` | Character | Headlamp on/off (on by default). |
| Esc | `ToggleMenu` | Controller | Opens/closes the menu with mouse cursor (`FInputModeGameAndUI` ↔ `FInputModeGameOnly`). |
| F3 | `ToggleDebug` | Controller | Toggles the debug overlay. |
| F1 | `ToggleHUD` | Controller | Hides/shows all HUD drawing (the menu overlay still draws when open). |
| F4 | raw key (`EKeys::F4`, `BindKey`) | Controller | Cycles `EExoDebugView` (Off → ChunkBounds → LOD → MaterialProbe → SdfProbe → Collision → Instability → OreProbe). |
| F5 | `QuickSave` | Controller | `Manager->SaveNow()` + toast (host/standalone only; clients get a host-only toast). |
| F12 | `Screenshot` | Controller | `FScreenshotRequest::RequestScreenshot(false)` (include `UnrealClient.h`). |
| `~` | engine console | — | Console commands (see §7). |

Input is only processed while the pawn is locally controlled and `AExoPlayerController::IsMenuOpen()` is false. Opening the menu calls `FlushPressedKeys()` so held keys never stick. Look input stays enabled while the pawn is frozen (so the player can look around during "Generating world..."); movement, jump and crouch are ignored while frozen.

Camera: `UCameraComponent` attached to the capsule at relative `(0, 0, 68)` (46 when crouched, smoothly interpolated), `bUsePawnControlRotation = true`, FOV 92. The camera component is the active camera on the pawn, so `AExoPlayerCharacter::GetCameraLocation()/GetCameraForward()` (control-rotation forward for the local player) and `PlayerCameraManager` POV agree; mining traces and HUD probes use the character helpers.

---

## 3. World boot flow

### Server / standalone / listen host

1. `AExoGameMode::InitGame(MapName, Options, ErrorMessage)` resolves the config:
   - defaults from `UExoWorldSettings` (`WorldSeed`, `SaveSlot`, `bAutoLoadSave`);
   - URL options `?Seed=<n>&SaveSlot=<name>&ResetSave=1|true|yes|on` (the listen-server travel URL);
   - command line `-Seed=<n> -SaveSlot=<name> -ResetSave` (highest priority).
   - `ResetSave` (or `bAutoLoadSave=false`) sets `bResetSave=true`.
2. `EnsureWorldBootstrapped()`: finds `AExoWorldManager` via `AExoWorldManager::Find` or spawns it (`AlwaysSpawn`), calls `Manager->InitializeWorld(Seed, Slot, bResetSave)` when not already ready, then `AExoWorldEnvironment::EnsureForWorld(World)`.
3. `HandleStartingNewPlayer_Implementation` re-runs the bootstrap defensively, then places/moves the single `APlayerStart` tagged `ExoWorldSpawn` at `Manager->GetSpawnPointCm()` with `Yaw = AExoGameMode::ComputeVistaYaw(...)`, then calls `Super`. `ChoosePlayerStart_Implementation` returns that tagged start when present.
4. `ComputeVistaYaw` samples `GetTerrainHeightCm(X, Y)` along 16 horizontal directions at 30 m, 60 m and 105 m from the spawn and prefers a rising far skyline without a wall close to the player. The yaw becomes the `APlayerStart` rotation; `FinishRestartPlayer` copies it into the control rotation, so the player spawns looking at the vista.
5. The character spawns at `FindSpawnPointCm()` (≈ 120-140 cm above the ground): the 90 cm capsule lands after a short drop.

### Dedicated server

The same game mode bootstraps the manager and world (no environment is spawned: `AExoWorldEnvironment::EnsureForWorld` returns null on `NM_DedicatedServer`). Pawns spawn per player through the same `APlayerStart`.

### Network client

The client never runs `AExoGameMode` world bootstrap. `AExoWorldManager` replicates the seed/slot; `OnRep_ReplicatedWorld` initializes the client's `UExoChunkSubsystem`. The local `AExoPlayerController::BeginPlay` calls `AExoWorldEnvironment::EnsureForWorld(GetWorld())` so clients also get the lighting rig. The spawned pawn stays frozen (`MOVE_None`, no gravity) until the client world is ready, the sync request has been sent and `UExoChunkSubsystem::IsAreaReadyForPawn(Location)` reports the 3×3 chunk neighbourhood plus the chunk below (`CZ` and `CZ-1`) as built. Clients spawn with the replicated rotation of the server pawn (the vista yaw from the same `APlayerStart`).

---

## 4. Networking flow

### RPC contract (implemented on `AExoPlayerController`)

```cpp
UFUNCTION(Server, Reliable, WithValidation) void Server_RequestDig(const FExoDigOp& Op);
UFUNCTION(Server, Reliable, WithValidation) void Server_RequestWorldSync(uint32 ClientLastSequence);
UFUNCTION(Client, Reliable) void Client_ReceiveDeltaBatch(const FExoDeltaBatch& Batch);
UFUNCTION(Client, Reliable) void Client_ReceiveSyncInfo(const FExoWorldSyncInfo& Info);
```

- `Server_RequestDig_Implementation` → `Manager->AuthoritativeApplyDig(Op, this)`.
  `_Validate` rejects NaN/inf, `RadiusCm` outside 1..300, `LengthCm` outside 0..640, `Profile > 2`, degenerate axis, and `bCollapse == true` (clients may only request regular tool digs). Full clamping, tool matching, range and rate-limit checks remain in `AExoWorldManager::AuthoritativeApplyDig` (and `FExoMiningTools::SanitizeClientDigOp`).
- `Server_RequestWorldSync_Implementation` → `Manager->HandleSyncRequest(this, ClientLastSequence)`; `_Validate` returns true.
- `Client_ReceiveDeltaBatch_Implementation`:
  1. ignores the batch when the manager is missing / not ready or `Batch.WorldSeed != Manager->GetWorldSeed()` (logged);
  2. resets sync state if the observed seed changed;
  3. feeds the batch through `FExoNetSyncTracker::AcceptBatch` (dedupe by `Sequence`, 256-entry out-of-order window, gap detection); ops with `Sequence <= LastReceivedSequence` are dropped;
  4. builds a filtered `FExoDeltaBatch` containing only the new ops (same `WorldSeed`, `bSyncBatch`, `BatchIndex`, `BatchCount`; `FirstSequence`/`LastSequence` = first/last new op sequence) and calls `Manager->ApplyClientBatch(Filtered)`;
  5. updates `LastReceivedSequence = Tracker.GetLastAppliedSequence()`, `LatestServerSequence` (max), `BatchesReceived`, `OpsReceived`, last-batch time, and marks sync complete when `bSyncInfoReceived && LastReceivedSequence >= LatestServerSequence`.
- `Client_ReceiveSyncInfo_Implementation`: validates the seed, stores `LatestServerSequence`/`TotalServerOps`, sets `bSyncInfoReceived`, clears the tracker resync flag when no gap is pending, sets `bSyncComplete = LastReceivedSequence >= Info.LatestSequence`, logs via `LogExoNet`.
- `RequestDig(Op)`: `HasAuthority()` → `Manager->AuthoritativeApplyDig(Op, this)`; otherwise `Server_RequestDig(Op)`.

### Client sync state machine (controller Tick)

- `UpdateWorldSync` runs on the local controller and on the authority.
- When `Manager->IsWorldReady()` and the subsystem is initialized: if the manager's seed differs from `ObservedWorldSeed`, `ResetSyncState(seed)` clears the frontier, stats, sync flags and re-pins the tracker (`FExoNetSyncTracker::Reset(seed, 0)`).
- Authority: `IsSyncComplete()` is always true; no requests are sent (the host applies digs locally through `RequestDig`).
- Client: once ready and `!bSyncRequested`, sets `bSyncRequested=true` and calls `Server_RequestWorldSync(LastReceivedSequence)`.
- While waiting, the client re-requests (throttled to one request per 1.25 s) if the tracker has a pending gap (`NeedsResync() && HasPendingGap()`) or no progress arrived for 3 s.
- The integrated manager sends all backlog batches (`bSyncBatch=true`) and finally `Client_ReceiveSyncInfo`; live ops afterwards arrive as `bSyncBatch=false` batches and take the same path.

### Sync stats for the HUD

`GetLastReceivedSequence()`, `GetLatestServerSequence()`, `GetTotalServerOps()`, `GetBatchesReceived()`, `GetOpsReceived()`, `IsSyncComplete()`, `GetLastBatchAgeSeconds()`, `GetPingSeconds()`, `GetJitterSeconds()`.

Ping note: `APlayerState::GetPingInMilliseconds()` returns **seconds** in UE5 (`ExactPing` is accumulated from the net driver's RTT values and `CompressedPing * 4.0` is seconds too), so `GetPingSeconds()` uses the value as-is and the HUD multiplies by 1000 for display. (The original brief suggested `* 0.001`; that would display 0 ms for a 50 ms ping.)

---

## 5. Character: mining, crouch, readiness, respawn

### Mining

Every frame on the locally controlled pawn (menu closed, not frozen, world initialized, local area ready):

1. Line trace from `GetCameraLocation()` along `GetCameraForward()` for `UExoWorldSettings::InteractRangeCm` (520 cm) against object type `ECC_WorldStatic` (chunks are `WorldStatic`; debris is `PhysicsBody` and is ignored). The hit actor must be an `AExoChunkActor`.
2. Material probe: `GetMaterialAtWorldCm(ImpactPoint - Normal*35)`; if `Air` → `ImpactPoint - Normal*60`; if still `Air` → `ImpactPoint`; final fallback `ImpactPoint - Normal*100`. Materials with `bMineable == false` (or `Air`) are shown in the HUD as not mineable and never charge.
3. Target identity = impact point (retarget if it moves > 25 cm), material and tool index. Any change resets progress to 0. When aiming at nothing mineable the charge is dropped.
4. While LMB is held and `MiningCooldownRemaining <= 0`: `MiningProgress += DeltaSeconds / FExoMiningTools::ComputeMiningTimeSeconds(Material, ToolIndex)`. Releasing LMB decays the charge at 1.5/s.
5. At `MiningProgress >= 1`: `Op = FExoMiningTools::MakeDigOp(ToolIndex, ImpactPoint, ImpactNormal, LocalSeed, 0)` → `PC->RequestDig(Op)` → `MiningProgress = 0`, `MiningCooldownRemaining = Tool.CooldownSeconds`, `++LocalSeed`, retarget next frame (the surface changed). Holding LMB keeps digging continuously.

No client-side prediction: on remote clients the edit appears when the authoritative batch comes back (`Client_ReceiveDeltaBatch` → `Manager->ApplyClientBatch` → `Subsystem->ApplyRemoteBatch`), normally one RTT later. The tool proxy kicks on every fired dig.

HUD getters: `GetToolIndex`, `GetMiningProgress` (0..1), `IsMining`, `IsMiningHeld`, `IsMiningReady`, `HasMiningTarget`, `IsTargetMineable`, `GetMiningTargetLocation`, `GetMiningTargetNormal`, `GetMiningTargetMaterial`, `GetMiningTimeNeeded`, `GetMiningCooldownRemaining`, `IsHeadlampOn`, `IsMovementFrozen`, `IsWorldWaiting`, `IsSprinting`, `IsCrouchToggled`, `GetLocalSeed`, `GetCameraLocation`, `GetCameraForward`.

`SetToolIndex(Index)` / `CycleTool()` validate `0 <= Index < FExoMiningTools::NumTools()` and reset the charge. `ExoTool <n>` calls `SetToolIndex`.

### Crouch

`ACharacter::Crouch()/UnCrouch()` with `NavAgentProps.bCanCrouch = true` and `CrouchedHalfHeight = 52`. The capsule centre drops 38 cm (feet stay planted); the camera's relative Z is interpolated every tick (14/s) between 68 (standing) and 46 (crouched): the eye drops from 158 cm to 98 cm above the feet. `MaxWalkSpeedCrouched = 260`; sprinting is disabled while crouched or crouch-toggled.

### Headlamp & tool proxy

- `USpotLightComponent` on the camera at `(20, 15, -10)` (camera-local: X forward, Y right, Z up), candelas, 9000 cd, attenuation 3200 cm, inner 18°, outer 38°, warm white `(1.0, 0.93, 0.82)`, shadows and volumetric scattering on. `SetHeadlampEnabled(false)` hides the light and zeroes intensity. The toggle is local/cosmetic (not replicated).
- `ToolMesh`: engine `/Engine/BasicShapes/Cylinder` scaled to ~3.4 × 32 cm at `(50, 22, -22)` relative to the camera, `bOnlyOwnerSee = true`, collision off, dark tint via a dynamic instance of `/Engine/BasicShapes/BasicShapeMaterial` (`Color` parameter). It bobs with movement and vibrates/kicks while mining.
- `RemoteBodyMesh`: the same cylinder scaled to a capsule-like proxy (0.56, 0.56, 1.55) attached to the capsule, `bOwnerNoSee = true`, so other players see a simple body instead of nothing. The skeletal mesh is unused (`OwnerNoSee`, no collision).

### World readiness freeze

`UpdateWorldReadiness` (locally controlled pawn, every tick):
`ready = Subsystem->IsWorldInitialized() && Manager->IsWorldReady() && Subsystem->IsAreaReadyForPawn(Location)`.

- Not ready → `bMovementFrozen = true`, `StopMovementImmediately()`, `SetMovementMode(MOVE_None)` (no gravity, no input), mining cancelled, HUD banner "Generating world...".
- Ready again → `SetMovementMode(MOVE_Falling)`; CharacterMovement switches to `Walking` on first ground contact.

### Out-of-world recovery

If `Location.Z < KillPlaneZ` (-9000 cm):
- Authority (standalone / listen host / dedicated server): `PerformRespawn()` teleports the capsule to `Subsystem->FindSpawnPointCm() + (0,0,20)` with `TeleportPhysics`, stops movement, clears mining.
- Remote client (locally controlled, not authority): predicts `PerformRespawn()` locally and sends `Server_Respawn()` (reliable). `Server_Respawn_Implementation` teleports the authoritative capsule the same way. Throttled to one attempt per second while below the plane.

`NotifyTeleported()` is called by the controller after `ExoTeleport` / world regeneration; it stops movement and clears the mining state.

---

## 6. HUD (`AExoHUD`)

All drawing happens in `DrawHUD()` on the engine `Canvas` with `GEngine->GetSmallFont()/GetMediumFont()/GetLargeFont()`, `DrawRect`, `DrawLine`, `DrawText` and `ProjectWorldLocationToScreen` + `DrawDebug*`. `UIScale = clamp(SizeY / 1080, 0.7, 1.75)`.

Draw order: menu overlay (when `PC->IsMenuOpen()`, regardless of F1, then return) → nothing if `PC->IsHudHidden()` → crosshair + mining bar → "Generating world..." banner → info panel → controls strip → toast → debug overlay (when `PC->IsDebugVisible()`).

- **Crosshair**: four lines with gap + centre dot, shadowed. White = nothing targeted; grey = target not mineable; amber = mineable target; amber→red lerp with charge; green = full charge (`IsMiningReady()`).
- **Mining bar**: under the crosshair while LMB is held or charge > 0; 25/50/75 % ticks; "BREAKING" label at full charge.
- **Info panel (top left, semi-transparent dark panel with amber accent)**: `EXOWORLD — STAGE 1`, seed/slot, position / biome / depth below surface (`Surface.HeightCm - Pos.Z`), chunk coord + current LOD, aim target (display name, hardness, distance, charge %) or "Aim —", tool name/index/radius/power/headlamp, chunks ready/loaded, pending jobs, last/avg gen and mesh ms, memory MB, active fragments/pool, ops applied, server sequence, opLog count, network line (`Net HOST …` or `Net SYNCED …` / `Net SYNC 120 / 131 ops …`), FPS (smoothed), ping+jitter ms, debug view name.
- **Controls strip (bottom left)**: auto-wrapped `WASD move | Space jump | Shift sprint | Ctrl crouch (C toggle) | LMB mine | Q tool | F lamp | F1 HUD | F3 debug | F4 view | F5 save | F12 screenshot | Esc menu | ~ console`.
- **Toast (bottom centre, above the strip)**: fades over the last 0.45 s, 3 s default (save, toggle, debug view, `Exo*` command results).
- **Menu overlay (Esc)**: dims the screen, centred panel with `EXOWORLD` title, `PAUSED / MENU`, seed/slot/HOST|CLIENT, the full controls list (14 rows), hints (`Esc — resume`, `F3 — debug overlay`, `F4 — cycle view`), the `~ console` command examples and `Stage 1 build`.
- **Debug legend (top right)**: title `DEBUG — <view>` plus view-specific colour meanings / probe stats.

### Debug views (F3 overlay, F4 cycles)

The overlay is bounded: chunk views sort loaded chunks by distance to the camera and draw at most 64 boxes (+ 20-22 labels); instability draws at most 40 spheres; probes use 121-125 `DrawDebugPoint`s. World-space debug primitives use one-frame `DrawDebug*` calls (`bPersistentLines=false`, `LifeTime=-1`); labels are projected through the player controller and skipped when behind the camera. Probes are centred on the current mining target, or on a camera trace hit up to 18 m ahead.

| View | What is drawn |
| --- | --- |
| `ChunkBounds` | Box per nearest chunk; white = ready, grey = still generating; label `(cx,cy,cz) LODn` on the 22 nearest ready chunks. |
| `LOD` | Same boxes coloured LOD0 green, LOD1 yellow, LOD2 orange, LOD3 red; label `LODn (cx,cy,cz)`. |
| `Collision` | Blue boxes + `COLLISION` labels for chunks with `bHasCollision`; thin grey outlines for visual-only chunks. |
| `MaterialProbe` | 5×5×5 grid of dots at 60 cm around the probe, coloured by `GetMaterialAtWorldCm` via `FExoMaterialRegistry::GetDebugColor`; dark blue-grey = air. |
| `SdfProbe` | 11×11 vertical slice (camera forward × world up +Z, right = up × forward, 80 cm spacing) through the probe: cyan = solid (`SampleLoadedSdfCm < 0`), orange = air, brightness = |SDF|. |
| `Instability` | Spheres at `GetInstabilityMarkers()` (green→red by stress) with `stress x.xx r yyy cm` labels. |
| `OreProbe` | 5×5×5 grid at 80 cm; only ore materials are drawn (material debug colour, larger points); the legend lists detected ore display names and counts. |
| `Off` | No world drawing; legend reminds that F4 cycles the views. |

---

## 7. Console commands (`AExoPlayerController`, `UFUNCTION(Exec)`)

| Command | Behaviour |
| --- | --- |
| `ExoSeed <n>` | Host/standalone: `Manager->RegenerateWorld(n, false)` then `HandleWorldRegenerated()` (reset sync state, clear toast, teleport local pawn to the new spawn + `(0,0,20)` and face the vista). Clients / non-standalone get a message ("server only" / "standalone only" — the manager only supports regeneration in standalone in Stage 1). |
| `ExoResetWorld <n>` | Same as `ExoSeed` with `bResetSave=true` (wipes that seed's save slot). |
| `ExoSave` | Host: `Manager->SaveNow()` + toast. Client: "server only". |
| `ExoDig <radius>` | Host/standalone only. Camera trace (300 m, WorldStatic) → spherical op; radius clamped 50..300; centre sunk into the surface by `min(100, radius * 0.7)` cm along `-ImpactNormal`; `Axis = -ImpactNormal`; `Seed` random byte, `Sequence=0`, `bCollapse=false`; `Manager->AuthoritativeApplyDig(Op, nullptr)` (bypasses the player tool range/rate limit). |
| `ExoTool <0..3>` | Selects the mining tool on the local character. |
| `ExoDebugView <0..7>` | Sets the `EExoDebugView` (0 off, 1 bounds, 2 LOD, 3 material, 4 SDF, 5 collision, 6 instability, 7 ore). |
| `ExoTeleport <x> <y>` | Teleports the local pawn to `(x, y, Subsystem->GetTerrainHeightCm(x, y) + 140)` (arguments are world X, world Y). |
| `ExoSetTime <hour>` | Cosmetic time of day (0..24): rotates the sun via `AExoWorldEnvironment::SetTimeOfDay`. |
| `ExoHelp` | Writes the command list to `LogExoWorld` and shows a toast. |

`ExoDig` detail: the brief asked for the centre 100 cm into the surface. That is what happens for large radii, but a 50 cm sphere centred 100 cm deep would not break the surface, so the inset is `min(100, radius * 0.7)` cm (`r=120 → 84 cm`, `r>=143 → 100 cm`, `r=50 → 35 cm`). `r=120` still carves a visible ~36 cm deep crater.

---

## 8. Lighting & post process (`AExoWorldEnvironment`)

`AExoWorldEnvironment::EnsureForWorld(UWorld*)` — returns the existing actor (found with `TActorIterator`) or spawns it locally (`bReplicates=false`); returns null on dedicated servers. `BeginPlay` builds five child actors once:

| Actor | Key settings |
| --- | --- |
| `ADirectionalLight` | Movable; 10 lux; linear `(1.0, 0.94, 0.84)`; rotation pitch −38°, yaw 35°; `bAtmosphereSunLight=true`, index 0; shadows on, `DynamicShadowDistanceMovableLight = 30000`, 4 cascades, source angle 0.5357°; indirect lighting 1.0; volumetric scattering 1.0; light-shaft occlusion off; casts volumetric shadow. |
| `ASkyAtmosphere` | Default Z-up planet at the world origin (default `PlanetTopAtAbsoluteWorldOrigin`), Mie scattering scale 0.004, Rayleigh 0.0331, multi-scattering 1.0, ground albedo (88, 82, 70), Mie scattering/absorption set explicitly. |
| `ASkyLight` | Movable, `SourceType = SLS_CapturedScene`, `bRealTimeCapture = true`, intensity 1.15, volumetric scattering 1.0, lower-hemisphere tint (0.018, 0.024, 0.04) with `bLowerHemisphereIsBlack=false`, cloud AO on, shadows on, `RecaptureSky()`. |
| `AExponentialHeightFog` | Density 0.012, height falloff 0.2, max opacity 0.85, start 2000 cm, cutoff 8000 cm; volumetric fog on, distance 8000 cm, start 400 cm, scattering distribution 0.6, extinction 1.0, albedo (196, 204, 214). |
| `APostProcessVolume` | `bUnbound=true`, weight 1, priority 1. Histogram auto exposure clamped to EV100 −2..6, bias 0. Bloom 0.35, vignette 0.3, film grain 0.15, AO 0.6, motion blur 0, lens flare 0.1, saturation 1.03, contrast 1.03, white temp 6300 K, tone curve amount 1.0 / expand gamut 0 (UE's default filmic curve), DoF focal distance 0 (off). |

Why EV100 −2..6: the sun is 10 lux, roughly 13 stops below real daylight, so the usual daylight exposure range would render the world black. Lumen GI/reflections, Virtual Shadow Maps and volumetric fog are enabled globally in `Config/DefaultEngine.ini`.

Accessors: `GetSunLight()`, `GetSkyLight()`, `GetSkyAtmosphere()`, `GetHeightFog()`, `GetPostProcess()`, `SetSunRotation(Pitch, Yaw)`, `GetSunPitch()`, `GetSunYaw()`, `SetTimeOfDay(Hour)` (06:00 sunrise +X, 12:00 ~72° elevation, 18:00 sunset −X, sun parked at −8° at night), `IsBuilt()`. All tunables in §9 are `UPROPERTY(EditAnywhere, BlueprintReadWrite)` and are read when the rig is built.

---

## 9. Tuning properties

### `AExoPlayerCharacter`
Camera: `StandingCameraZ 68`, `CrouchedCameraZ 46`, `CameraFieldOfView 92`, `LookPitchLimitDegrees 85`.
Movement: `WalkSpeed 560`, `SprintSpeed 880`, `CrouchSpeed 260`, `JumpVelocity 470`, `AirControl 0.28`, `MaxWalkableFloorAngle 48`, `MaxStepHeightCm 48`, `CrouchedHalfHeight 52`, `KillPlaneZ -9000`.
Mining: `MiningProbeDepthCm 35`, `MiningProbeDeepDepthCm 60`, `MiningRetargetDistanceCm 25`, `MiningDecayPerSecond 1.5`.
Headlamp: `HeadlampIntensityCandelas 9000`, `HeadlampAttenuationRadiusCm 3200`, `HeadlampInnerConeDegrees 18`, `HeadlampOuterConeDegrees 38`, `HeadlampColor (1.0, 0.93, 0.82)`.
Proxies: `ToolColor`, `BodyColor`.

### `AExoWorldEnvironment`
Sun: `SunIntensity 10`, `SunColor`, `SunPitchDegrees -38`, `SunYawDegrees 35`, `SunDynamicShadowDistanceCm 30000`, `SunIndirectLightingIntensity 1.0`, `SunVolumetricScatteringIntensity 1.0`, `SunSourceAngleDegrees 0.5357`.
Sky: `SkyLightIntensity 1.15`, `SkyLightVolumetricScatteringIntensity 1.0`, `SkyLowerHemisphereColor`, `AtmosphereMieScatteringScale 0.004`, `AtmosphereRayleighScatteringScale 0.0331`, `AtmosphereMultiScatteringFactor 1.0`, `AtmosphereGroundAlbedo`, `AtmosphereAerialPerspectiveDistanceScale 1.0`.
Fog: `FogDensity 0.012`, `FogHeightFalloff 0.2`, `FogMaxOpacity 0.85`, `FogStartDistanceCm 2000`, `FogCutoffDistanceCm 8000`, `FogVolumetricDistanceCm 8000`, `FogVolumetricScatteringDistribution 0.6`, `FogVolumetricExtinctionScale 1.0`, `FogVolumetricAlbedo`, `FogVolumetricStartDistanceCm 400`.
Post: `AutoExposureMinEV100 -2`, `AutoExposureMaxEV100 6`, `ExposureCompensation 0`, `BloomIntensity 0.35`, `VignetteIntensity 0.3`, `FilmGrainIntensity 0.15`, `AmbientOcclusionIntensity 0.6`, `MotionBlurAmount 0`, `LensFlareIntensity 0.1`, `ColorSaturation 1.03`, `ColorContrast 1.03`, `WhiteTemperature 6300`.

### `AExoGameMode`
No editable tunables; configuration comes from `UExoWorldSettings`, URL options and the command line (see §3).

---

## 10. Contract notes, assumptions and known limitations

1. **World axis**: Z-up (see the top of this document). During development the generator briefly used a Y-up layout; the final generator, subsystem streaming, geology, stability solver and gameplay code are all Z-up now. My character/controller/HUD/game mode were adapted back to Z-up once the generator was converted.
2. **`UExoChunkSubsystem::SampleSurface(WorldPosCm)`** currently calls `Generator.SampleSurface(WorldPosCm.X, WorldPosCm.Z)` while the Z-up generator expects the horizontal world `(X, Y)` (the subsystem's own `GetSurfaceMaterial` already passes `(X, Y)`). To stay correct either way, the HUD reads the surface sample through `Subsystem->GetGenerator().SampleSurface(Pos.X, Pos.Y)` directly; the subsystem wrapper should be changed to `WorldPosCm.Y` for other callers. `GetTerrainHeightCm(A, B)` / `GetHeightCm(A, B)` take the two horizontal world coordinates in order (A = world X, B = world Y), which is how the game mode vista search and `ExoTeleport` call them.
3. **`AExoWorldManager::RegenerateWorld`** only works in `NM_Standalone` (returns false otherwise); `ExoSeed`/`ExoResetWorld` on a listen server or dedicated server print a failure toast. Clients get "server only".
4. **Quick save on clients** only shows a host-only toast (the manager's `SaveNow` is authority-only).
5. **No client-side dig prediction**: remote clients see a dig after the confirmed batch round-trip. Progress/cooldown is local UI only.
6. **Headlamp toggle is cosmetic/local** (not replicated); remote players' lamps always appear on. Remote body proxies are plain cylinders attached to the capsule.
7. **Ping units**: see §4 (`GetPingSeconds()` returns seconds without the `* 0.001` suggested in the brief).
8. **`ExoDig` centre inset** is `min(100, radius*0.7)` cm instead of a flat 100 cm so small radii still break the surface (§7).
9. **Mining trace requires the hit actor to be an `AExoChunkActor`**; any other `WorldStatic` actor (e.g. a future prop) is ignored.
10. **`bDeltaLogTruncated`**: the client stores the sync info and logs it, but Stage 1 has no snapshot recovery; the integrated manager never sets the flag (`bLoggedTruncated` is always false).
11. **Environment on clients**: every client spawns its own `AExoWorldEnvironment` locally in `AExoPlayerController::BeginPlay` (or earlier via the game mode on the host). If the map also contains hand-placed lights, both rigs will be active.
12. **No audio**: mining / footstep / ambient sound is out of scope for this stage.
13. `FExoNetSyncTracker` in the controller is the client-side dedupe path; the manager's own `ApplyClientBatch` also validates seed and ready state.
14. **Player start**: a single `APlayerStart` tagged `ExoWorldSpawn` is created/moved by the game mode; an extra `PlayerStart` placed in the map by hand is ignored by `ChoosePlayerStart_Implementation` while the tagged one exists.
15. **Menu does not pause the game** (`bPauseable = false`): it only switches input mode and shows the overlay, so multiplayer/listen-server sessions keep running.
