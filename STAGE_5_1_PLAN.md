# STAGE 5.1 — Character model, owned-tool gating, loose rocks, held item viewmodel, mouse sensitivity, progress bars

User requests (6):
1. Realistic human character model with run / walk / crouch / jump animations for OTHER players (third-person remote bodies).
2. Tool switching only between tools the player actually owns in the inventory; Q cycles only owned tools (if none — bare hand);
   within one tool type the fastest/highest-tier owned tool is chosen. Chopping trees and digging soil/sand (loose materials)
   must be possible by hand without any tool.
3. Small loose stones lying in the world, pickable with F, with an outline/highlight when aimed at.
4. First-person hand shows the actually selected item / block blueprint (selected hotbar slot or the block being placed in build mode).
5. Mouse sensitivity setting in Settings → Controls.
6. Progress bar in HUD while chopping a tree or aiming at a damaged/incomplete block (future block damage).

Integration contract (keep names):
- `EExoInteractKind::PickRock = 8`, `FExoInteractionInfo::Progress01` (already added in `Stage4/ExoStage4Types.h`).
- Loose rocks: `Source/ExoWorld/Rocks/ExoLooseRockSubsystem.h` (new, Agent ROCKS):
  `UExoLooseRockSubsystem : UTickableWorldSubsystem` with `static Get(WorldContext)`;
  `bool FindRockTarget(AExoPlayerController* PC, FExoInteractionInfo& OutInfo) const` (aim cone/nearest rock
  within 260 cm; fills Kind=PickRock, KeyLabel "F", Action EXOLOC("Подобрать","Pick up"), Target EXOLOC("Камень","Stone"),
  TargetId = rock id, WorldLocation; also drives hover highlight); `void RequestPickRock(AExoPlayerController* PC, int32 RockId)`;
  `void HandlePickEvent(int32 RockId)` (client/server removal); `bool IsRockAvailable(int32 RockId) const`.
  Agent TOOLS calls `UExoLooseRockSubsystem::Get(PC)->FindRockTarget(PC, Info)` in `ExoInteraction::Compute` (priority after
  functional block `UseBlock`, before item pickups? order: UseBlock → PickRock → pickups → harvest → drink → mallet)
  and `RequestPickRock(PC, Info.TargetId)` in `Execute`. Agent ROCKS adds PC RPCs
  `Server_RequestPickRock(int32 RockId)` + `Client_ReceiveRockPick(int32 RockId)` (and client sync when ready) in `Character/ExoPlayerController.h/.cpp`.
- Tool rules (Agent TOOLS): tool item ids: `tool_axe` (woodcutting), `tool_pickaxe` (mining, basic), `tool_mallet` (build),
  new drill tool items in `ExoItems` + recipes: `tool_borer` (Pulse Borer, tier 1), `tool_widebore` (Wide Bore, tier 2),
  `tool_tunnel` (Tunnel Cutter, tier 3), `tool_directional` (Directional Drill, tier 4) mapped onto `FExoMiningTools` indices 0..3;
  `ExoMiningTools` gets an extra spec for pickaxe (index 4, slower than drills). Starting kit keeps `tool_axe`, `tool_pickaxe`,
  `tool_mallet` (no drills; drills crafted). Q cycles only owned tool kinds [axe ↔ best owned mining tool (pickaxe or owned
  drills, highest tier/speed)] + mallet without effects? (mallet remains a passive build tool; Q only axe/mining). R toggles
  axe/mining only if that kind is owned. No owned tool → Hand mode. Bare hand: chop trees with low damage (e.g. 10), dig only
  loose materials (Soil, Sand) at slow speed (×0.55, small radius via pickaxe-like dig op) — stone/ore/others cannot be mined
  by hand (progress doesn't advance + HUD hint "Нужна кирка или бур"); pickaxe/drills dig all materials (pickaxe ×1.6,
  drills per ExoMiningTools spec; pickaxe/drill requirement enforced). Axe damage 34, hand 10, other tools 8. Wood yield:
  axe ×1.5 handled in `UExoTreeSubsystem::ApplyAxeHit` if trivial (owner check CountItem(tool_axe)) — optional.
  Sensitivity: multiply `TurnInput`/`LookUpInput` axis values by `[ExoWorld.Settings] MouseSensitivity` (float, default 1.0,
  clamp 0.2..3.0) read via GConfig (cache 0.5 s). Agent TOOLS owns Character gameplay sections: `CycleToolPressed`,
  `ToggleAxeMode`, `MinePressed`/`MineReleased`, `UpdateMining`, `PerformAxeHit`, `TurnInput`, `LookUpInput`, tool helpers.
- Viewmodel / remote body (Agent CHAR): `Character/ExoCharacterVisuals.h/.cpp` (new) or components; may edit Character in
  `ApplyToolMeshForMode`, `UpdateToolVisual`, `StartAxeSwing` visual kick, `RemoteBodyMesh` creation/visibility, Tick call
  of new visual update only. Shows in first person: selected hotbar item / pinned block / build-mode block (priority build
  block > pinned block > hotbar item) with actual mesh (tools: SM_Axe, SM_Tool_Mallet, SM_Tool_Pickaxe, drill meshes;
  construction blocks: `/Game/Construction/Meshes/SM_Con_*` scaled small; resources: small representative mesh or tinted cube);
  remote players (non-owner): realistic human model with Walk/Run/Crouch/Jump animations driven by velocity/crouch/movement
  state (skeletal mesh+anims if a suitable free/CC0 asset can be obtained, else procedural articulated humanoid with smooth
  code animation; must be honest in report). New assets under `/Game/Characters` (AlwaysCook added).
- Rocks (Agent ROCKS): procedural small rock meshes (`/Game/Rocks/Meshes/SM_LooseRock_*`, 3–5 variants, PBR stone material),
  deterministic scatter (~1–3 per 32 m chunk on dry land above water, not blocking spawn), HISM per chunk via rock world actor,
  hover highlight: separate outline/shell mesh (slightly scaled, emissive orange / translucent) at aimed rock + F prompt;
  pickup grants `stone` ×1–2 to inventory, removes rock (replicated RPC + persisted picked ids in
  `Saved/WorldSaves/<slot>/rocks.exost`); budget friendly (no per-rock actors for visuals).
- UI (Agent UI): mouse sensitivity slider in Settings → Controls (`MouseSensitivity` 0.2–3.0, default 1.0, persists via
  `UExoUISubsystem` settings, Reset→1.0, Apply saves); HUD progress bar (#6) for trees (while axe target hit: tree HP% from
  `FExoAxeTarget::Health/MaxHealth`, name Ольха чёрная; show near bottom-centre above prompt/hotbar, smooth fade, orange/red
  fill) and for placed blocks (`ExoInteraction::Compute` → UpgradeBlock with `Progress01` → bar "Постройка N%"); prompt label
  for `PickRock` (action "Подобрать"/"Pick up", key F); item icons for `tool_borer/tool_widebore/tool_tunnel/tool_directional`
  (distinct drill glyphs/colours); hotbar/inventory display of drill tools works automatically.

## Ownership summary
| Agent | Files |
|---|---|
| TOOLS | `Character/ExoPlayerCharacter.h/.cpp` (gameplay/tool/input sections only; NOT viewmodel/RemoteBodyMesh sections), `Mining/ExoMiningTools.*`, `Stage4/ExoItemRegistry.h/.cpp` (drill items+recipes+self-tests), `Stage4/ExoInteraction.h/.cpp` (PickRock branch, Progress01, prompt updates), `Stage4/ExoInventoryComponent.cpp` (starting kit unchanged/hotbar auto tools incl. drills via category Tool already), `Tests/ExoSelfTestCommandlet.cpp` (update crafting selftest counts in Stage 4 core if recipe count changes; Stage 5 crafting selftests add drill recipes) |
| CHAR | `Character/ExoCharacterVisuals.h/.cpp` (new), `Character/ExoPlayerCharacter.cpp/.h` (ONLY viewmodel/RemoteBodyMesh/visual update sections), `Scripts/character/*`, `SourceArt/Characters/*`, `Content/Characters/*`, `Content/Construction/Meshes/SM_Tool_*.uasset` (drill viewmodel meshes if generated), docs `CHARACTER_VISUALS.md` |
| ROCKS | `Rocks/*` (new), `Character/ExoPlayerController.h/.cpp` (rock RPCs + optional QA exec), `Scripts/rocks/*` or `Scripts/construction/gen_loose_rocks.py`, `SourceArt/Rocks/*`, `Content/Rocks/*`, `Tests/ExoSelfTestCommandlet.cpp` (append small Stage 5.1 rock selftest block at end or fold into own lines), docs |
| UI | `UI/ExoUISubsystem.h/.cpp` (settings `MouseSensitivity` default + apply/save/reset), `UI/SExoMainMenu.cpp` (Controls slider), `UI/SExoHud.cpp` (progress bars, PickRock prompt, any tool hints), `UI/ExoUIStyle.cpp/.h` (drill icons, sensitivity slider support reuse), `UI/SExoInventory.cpp` (only if drill icons/edible/etc. need), `Tests` none |

Build: `$env:UE_SDKS_ROOT='D:\BuildTools'; & 'D:\Epic Games\UE_5.9\Engine\Build\BatchFiles\Build.bat' ExoWorldEditor Win64 Development "-Project=C:\Users\vital\OneDrive\Desktop\ExoWorld\ExoWorld.uproject" -WaitMutex -FromMsBuild -NoHotReload` (retry; other agents in flight). Selftest: `UnrealEditor-Cmd.exe <uproject> -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput` (currently 319 checks, 0 failures; total will grow). Windowed QA: `UnrealEditor.exe <uproject> "/Game/Maps/ExoWorld?SaveSlot=QAxxx&ResetSave=1&SkipMenu=1&Quality=Medium" -game -windowed -ResX=1920 -ResY=1080 -WinX=20 -WinY=20 -nosplash -abslog=<log>`; input via `Scripts/game_input.py`/`Scripts/capture_window.py` or ctypes; gameplay QA commands `-ExoConDemo`, `ExoConBuild`; QA cvars `Exo.UI.*`. User screenshots: `Docs/Screenshots/stage51_*.png`.
