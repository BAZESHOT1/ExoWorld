# Stage 5.2 — Real 3D block previews in the Building menu (Inventory → «Строительство» / quick-build B menu)

User request (RU): «В меню строительных блоков в списках, а так же во вращающейся миниатюре должны быть реальные 3D модели этих блоков — это важно, реализуй в этой итерации».

Delivered:
1. **Every row of the block list** now shows a real rendered 3D thumbnail of that block (its actual `/Game/Construction/Meshes/SM_Con_*` mesh with its PBR materials, 3/4 studio view, 128×128, cached per block).
2. **The rotating preview card** shows the selected block's actual StaticMesh (real geometry + PBR materials) on a turntable camera — auto-rotating (24°/s, resumes ~1.2 s after a drag), drag-to-rotate in yaw/pitch (existing drag UX unchanged, the card outline turns orange while dragging), updating when another block is selected. Works for all 32 registry blocks including the Stage 5.2 additions (`iron_sheathing`, `iron_frame`, `pipe_corner`, `pipe_t`, `pipe_x`, `pipe_corner_t`, `wind_turbine_small`, `assembler_advanced`, `base_panel`).
3. The Build tab now shows the new **«Металл» / “Metal”** category chip (all `EExoBlockCategory` values are generated from the enum) and lists the new metal blocks (pipes, iron sheathing/frame, …).
4. The legacy 2D atlas icon and the software-rasterised cube are kept only as fallbacks (headless / null-RHI / dedicated server / mesh load failure / before a thumbnail has been validated).

Build: `ExoWorldEditor Win64 Development` — **Succeeded** (final link after the last edit, `bp_build17.log`).
Self-test: `UnrealEditor-Cmd.exe <uproject> -run=ExoSelfTest …` → **415 checks, 0 failures**.

---

## Files

| File | Status | Contents |
|---|---|---|
| `Source/ExoWorld/UI/ExoBlockPreviewSubsystem.h` | **new** | `UExoBlockPreviewSubsystem : UTickableWorldSubsystem` (public API, state, UPROPERTY refs) |
| `Source/ExoWorld/UI/ExoBlockPreviewSubsystem.cpp` | **new** | Preview stage, studio lights, two scene captures, thumbnail queue / refresh / validation, QA cvars |
| `Source/ExoWorld/UI/SExoInventory.cpp` | changed | Build tab: 3D thumbnail tiles in the block list, real-model preview card, active-state hand-off, Metal chip, preview helper functions, fallbacks kept |
| `Docs/Screenshots/stage52_*.png` | new | QA screenshots (see below) |

No edits to `ExoUISubsystem.*`, `ExoUIStyle.*`, `SExoControlPanel.cpp`, `SExoHud.cpp`, `SExoBasePanel.cpp`, `SExoSpawnSelect.cpp`, tests or any Construction/Character/Water code. No new asset, material, module or Build.cs dependency was needed (Engine/RenderCore/RHI were already linked).

---

## 1. `UExoBlockPreviewSubsystem` — the preview stage

* **World subsystem** (`ShouldCreateSubsystem`: only `EWorldType::Game` / `PIE` and only when `FApp::CanEverRender()`; net dedicated server is rejected at stage creation). Created lazily — nothing is spawned until `SExoInventory` first paints the Build tab.
* **Stage actor** (`SpawnActor<AActor>` at `(0, 0, −250000)` — 2.5 km below the world, `RF_Transient`). Its mesh component is additionally flagged `bVisibleInSceneCaptureOnly = true`, so the game camera can never draw it.
  * `USceneComponent` root → `UStaticMeshComponent` (Movable, no collision, no overlap, no navigation, no shadows, no decals, no GI/DF/reflection/ray-tracing contribution).
  * **Three studio point lights** (Movable, `ELightUnits::Candelas`, no shadows, inverse-square falloff), fixed around the stage so the orbiting camera sees a natural turntable: warm-white **key** (az −100°, el 42°, 3.6× bounding radius, 36 cd default), cool dim **fill** (az −12°, el 8°, 4.2×, 11 cd), orange **rim** (az +72°, el 38°, 3.8×, 26 cd). Intensities are normalised by `(radius / 50)²` and light distances scale with the bounding radius so a 16 cm slab and a 2 m turbine get the same exposure.
  * **Two `USceneCaptureComponent2D`** (`ExoBlockPreviewCaptureMain`, `ExoBlockPreviewCaptureThumb`): `bCaptureEveryFrame=false`, `bAlwaysPersistRenderingState=true`, `CaptureSource=SCS_FinalColorLDR`, `CompositeMode=Overwrite`, `FOV 32°`, square targets. `CaptureScene()` is called explicitly from `Tick` (main ≈ 30 Hz + immediately on block change; one thumbnail per tick).
* **What the captures see** (this is what makes it look like a clean studio render):
  * `PrimitiveRenderMode = PRM_UseShowOnlyList` + `ShowOnlyActors = { stage actor }` → the mesh + the 3 stage lights only, black background (no landscape/water/foliage/other actors).
  * **Lighting-channel masking**: the captures enable only view-lighting channel 1 (`ViewLightingChannels.bViewChannel1 = true`, channel 0 off) and the three stage lights are set to affect only view channel 1 (`ULightComponent::ViewLightingChannels`). The world's directional sun, sky light, sky atmosphere and any other world light (default view channel 0) are therefore completely excluded — without this the sun/skylight blew the preview out to pure white.
  * **Show flags** (set directly and through `SetShowFlagSettings` so `OnRegister` cannot undo them): no Atmosphere, Fog, Cloud, VolumetricFog, SkyLighting, Bloom, MotionBlur, AmbientOcclusion, ScreenSpaceAO, DistanceFieldAO, GlobalIllumination, LumenGlobalIllumination/LumenReflections, ScreenSpaceReflections, ReflectionEnvironment, DynamicShadows, ContactShadows, Landscape, InstancedFoliage/Grass, Decals, Particles, SeparateTranslucency; StaticMeshes, Lighting, DeferredLighting, Specular, Translucency, AntiAliasing, PostProcessing stay on; TemporalAA and EyeAdaptation off.
  * **Post-process**: manual exposure (`AEM_Manual`, physical-camera exposure off) with **−3.0 EV** default (tuned: +3 stops of light were needed to bring 36 cd at ~2 m into a natural PBR range), Bloom 0, Vignette 0, Motion Blur 0, Grain 0, Scene Fringe 0, AO 0, Lens Flare 0, Lumen GI/reflections None.
* **Mesh normalisation**: the mesh's bounds are centred on the stage pivot and uniformly scaled so the largest half-extent = 50 cm (1 m block → 100×100×100 uu); the camera orbit distance for every block = `boundingSphereRadius / sin(FOV/2) × 0.97` so the whole block always fits with a small margin. The mesh keeps its own asset materials (no overrides) — the real PBR look.
* **Main preview API** (used by `SExoInventory`): `SetMainBlock(BlockId)` (returns false when the block is unknown / has no mesh / stage unavailable), `SetMainSpin(YawDeg, PitchDeg)` (camera azimuth = −60° − yaw; pitch = camera elevation clamped ±75°), `IsMainPreviewReady()`, `GetMainPreviewTexture()` (256×256 RGBA8 `UTextureRenderTarget2D`), `GetMainPreviewSize()`.
* **Thumbnail API**: `GetBlockThumbnail(BlockId)` → returns the 128×128 RT only when its capture has been validated as non-empty; otherwise queues it (visible rows are pushed to the front of the queue) and returns nullptr so the row keeps the 2D icon.
  * At stage creation **32 thumbnail render targets are pre-created** (one per registry block; 32 × 128×128 RGBA8 = 2 MB) so a capture never writes into a brand-new target.
  * One thumbnail capture per tick (one capture component can only render one target per frame). After the last time-based-sensitive frames the queue drains in ~0.5–1 s; the visible rows (front-queued) are done first.
  * **Automatic second pass**: ~1.2 s after the first pass drains, all 32 thumbnails are re-rendered into the same targets (`StartThumbRefresh`), because the very first captures right after the stage spawn can race asset/shader readiness.
  * **Self-healing validation** (`ValidateThumb`): ≥ 0.12 s after each capture the 128×128 target is read back (`FTextureRenderTargetResource::ReadPixels`) and checked for at least 48 pixels brighter than the black background. An empty (black) result recreates the target (if it was never validated) and re-queues the block for another capture — up to 5 tries per pass (each refresh pass resets the budget). A thumbnail is exposed to the UI only after it passes validation, then stays cached for the session.
* **Activity / cost control**: `SetActive(true)` is called on every `SExoInventory::OnPaint` while the Build tab is painted; it refreshes a 0.75 s "hot" timer. `Tick` runs only while hot (`IsTickable()` returns `bActive`); when the inventory closes, the tab changes, or painting stops, captures stop within ≤ 0.75 s and no world tick is spent at all. `SetActive(false)` (destructor / other tabs) stops immediately. Nothing is captured while the HUD is hidden behind the pause menu, etc.
* **Headless fallback**: no subsystem in commandlets/`-nullrhi`/dedicated; `SExoInventory` keeps the Stage 5 software cube + 2D icons.
* **QA / tuning cvars** (all `ECVF_Cheat`, harmless):
  `Exo.UI.PreviewKey`, `PreviewFill`, `PreviewRim` (candles), `PreviewExposure` (EV, default −3), `PreviewLightDist`, `PreviewFov`, `PreviewThumbYaw` (default −22°), `PreviewThumbPitch` (default 20°), `PreviewRefresh` (1 → re-render all thumbnails once), `PreviewLog` (1 → once-per-second stats line + per-thumbnail log line incl. mesh, radius, camera, RT size, pending count and any “came out empty” retries).

## 2. `SExoInventory.cpp` integration (Build tab / quick-build B menu)

* `OnPaint`: resolves the subsystem from `U->GetWorld()` and calls `SetActive(Tab == Build)` on every paint (the subsystem is hot only while the Build tab is painted). Destructor calls `SetActive(false)`.
* **Block list rows** (`PaintBuildBody`): each row draws a rounded dark tile (40·S, radius 8·S, slightly orange-tinted border on the selected row) and inside it the block's 128×128 thumbnail RT (`FSlateBrush` with `SetResourceObject(RT)`, inset 2·S), requested through `GetBlockThumbnail(B->Id)`; until the thumbnail is validated (or without the 3D stage) the previous `ExoUI::DrawItemIcon(IconId, Tint)` 2D icon is drawn in the same tile. Row layout, name, footprint lines, cost icons, affordability dot, selection bar, scrollbar, drag-to-hotbar and double-click behaviour are untouched.
* **Preview card** (`PaintBuildBody`): `UpdatePreview(B)` now forwards the selected block id + the existing `PreviewYawDeg`/`PreviewPitchDeg` (auto-rotate 24°/s, drag pause/resume logic unchanged, drag sensitivity 0.55°/px yaw, 0.45°/px pitch) to the subsystem and returns early when the main preview is ready (the software rasteriser is skipped). The card is drawn as a near-black glass tile (`rgba(0.020,0.022,0.028,0.96)`, radius 13·S, drop shadow) with the 256×256 RT brush inset 2·S; the outline turns orange while dragging (`bPreviewDrag`) and a small «rotate» glyph sits in the top-right corner. When the 3D stage is unavailable the old software cube branch runs unchanged.
* **Categories**: Build filter chips are generated for every `EExoBlockCategory` (`Wood`, `Stone`, `Functional`, `Metal`) → «Все / Деревянные / Каменные / Функциональные / Металл»; filter clamp and the `bfilter` QA op accept 0..4; `BlockCategoryLabelDisp` has a Metal fallback label.
* Helpers added: `SetupRTBrush`, `GetPreviewSub`, members `PreviewSub`, `PreviewRTBrush`/`PreviewRTBrushTex`, `BlockThumbBrushes` (one `FSlateBrush` per block id).

---

## 3. QA (windowed, `-game -windowed -ResX=1920 -ResY=1080 -WinX=20 -WinY=20`, `SaveSlot=QA52Preview&ResetSave=1&SkipMenu=1&Quality=Medium`)

Driver: `-ExecCmds=Exo.UI.PreviewLog 1, Exo.UI.QAInvScript 'wait 4.0; open 2; wait 9.0; mark list; … bselect wood_stairs; … bfilter 4; bselect pipe_corner; … bfilter 3; bselect wind_turbine_small; … bselect assembler_advanced; …'`, screenshots captured with `PrintWindow` at each `ExoUI QA: MARK` (`Saved/Logs/qa52_preview.log`).

### Screenshots (`Docs/Screenshots/`)

| File | What it shows |
|---|---|
| `stage52_build_list_3d.png` | Build tab «Все»: 7 visible rows each with a distinct real 3D thumbnail (wooden crate, stone cube, wooden wall, stone wall, wooden plank floor, stone slab, hanging-beam wooden ceiling) + preview card with the real wooden-block mesh (PBR wood planks, metal corner brackets) |
| `stage52_build_preview_wood_stairs.png` | selected «Деревянные ступени» — real stairs mesh in the rotating preview card (3/4 view, wood grain) |
| `stage52_build_preview_wood_stairs_rotate2.png` | the same block captured 1.5 s later → clearly different orbit angle (auto-rotation live; camera stepped ~36°) |
| `stage52_build_preview_pipe_corner.png` | «Металл» category: steel-sheathing cube, iron frame, pipe corner, T-pipe, X-pipe, corner-T thumbnails; preview card = white/silver elbow pipe with orange flanges (real mesh + PBR metal) |
| `stage52_build_preview_wind_turbine.png` | «Функциональные» category thumbnails (conveyor, container, batteries, solar panel, refiner, assembler) + preview card = «Ветрогенератор малый» tower + rotor mesh (`SM_Con_wind_turbine`) |
| `stage52_build_preview_assembler.png` | preview card = «Продвинутый сборщик» (`SM_Con_assembler_advanced`, dark PBR machine) |
| `stage52_build_1280x720.png` | the same Build tab at 1280×720 windowed — thumbnails and preview card scale correctly with `S = 0.667` |

All row tiles were also checked numerically (max RGB channel per tile 220–248, i.e. not black) and the preview cards show shaded, textured models.

### Rotation / drag

* Auto-rotation: two captures 1.5 s apart differ in viewing angle (see `…_rotate2.png`), driven by the existing 24°/s yaw advance in `UpdatePreview` → `SetMainSpin`.
* Real OS mouse drag on the preview card (`Saved/Logs/qa52_drag.log`): press LMB on the card, drag (+84, +24) px, release → the card outline turns orange during the drag, the model turns to the dragged yaw/pitch, and after release the outline returns to grey (captures `drag_0_before.png` / `drag_1_mid.png` / `drag_2_after.png`, temp folder). The camera orbit follows the drag (camera azimuth −60° − yaw, elevation = pitch).

### Log / performance evidence (`Saved/Logs/qa52_preview.log`)

```
ExoBlockPreview: stage ready at (0, 0, -250000) - main RT 256x256, thumb RT 128x128, FOV 32, key/fill/rim 36/11/26 cd.
ExoBlockPreview: thumbnail 'wood_block' came out empty (try 1/5) - re-capturing into a fresh target.   (×32 on the overloaded QA machine)
ExoBlockPreview: thumbnail 'wood_floor' came out empty (try 2/5) ...
ExoBlockPreview: thumbnail refresh queued (32 blocks).
ExoBlockPreview: main=assembler_advanced yaw=1 pitch=22 ready=1 captures=2276 thumbs=32 pending=0 lastCap=0.14 ms.
```

* `captures=2276` over the ~2.5 min open session (≈ 15–30 Hz depending on the machine load), `thumbs=32 pending=0` → all 32 registry thumbnails rendered and validated.
* Capture call cost (`CaptureScene()` enqueue on the game thread): **0.05–0.45 ms** typical, 1.7 ms worst observed during QA (other agents' instances were running in parallel on this machine at the same time).
* Resource use: main RT 256 KB + 32 × 64 KB thumbnails = 2.25 MB VRAM; 1 static mesh component, 3 point lights, 2 scene captures. No capture at all while the inventory is closed / on another tab (tick unregisters via `IsTickable()`).

---

## 4. Limitations / notes

* The capture background is black; the UI blends it with a near-black card/tile and insets the RT 2·S inside the rounded frame (Slate has no rounded texture mask), so the preview sits inside a rounded dark frame rather than having rounded texture corners itself.
* On a heavily loaded machine the very first thumbnail captures right after the Build tab opens can come out black (the world is still compiling shaders/preparing textures). The subsystem detects this by reading the target back, re-captures (recreating the target if needed, up to 5 tries) and also runs one automatic full refresh pass ~1.2 s after the first pass; rows keep showing the 2D atlas icon until their 3D thumbnail is validated. In the QA run all 32 thumbnails were valid ~2–3 s after opening the tab.
* `wind_turbine_small` previews the complete tower+rotor mesh (`SM_Con_wind_turbine`) without the separate spinning rotor animation (static preview, as are all blocks).
* The original Stage 5 software-rasterised cube and 2D icons remain in the code as fallbacks for headless/`-nullrhi` runs or mesh load failures.
* QA driver scripts are temporary files under `C:\Users\vital\AppData\Local\Temp\opencode\` (`qa51_marks.py`, `qa52_720.py`, `qa52_drag.py`, …); logs are in `Saved/Logs/qa52_*.log`.
