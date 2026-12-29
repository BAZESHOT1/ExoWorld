# Stage 5.1 — UI (Agent UI)

Scope: Settings → Controls mouse sensitivity slider, HUD progress bars (tree chopping / placed block construction),
`PickRock` interaction prompt label, drill tool icons (`tool_drill_1..4`), plus QA hooks used to verify them.

Build: `ExoWorldEditor Win64 Development` — **Succeeded** (twice, after the last edits: `ui_build3.log`, `ui_build4.log`, `ui_build7.log`).
All QA runs: `UnrealEditor.exe <uproject> "/Game/Maps/ExoWorld?SaveSlot=...&ResetSave=1&SkipMenu=1&Quality=Medium" -game -windowed -ResX=1920 -ResY=1080 -WinX=20 -WinY=20 -nosplash -abslog=<log>`.

---

## 0. Unity-build fix (touched SExoInventory.cpp / SExoControlPanel.cpp / ExoUISubsystem.cpp / SExoMainMenu.cpp)

Adding the Stage 5.1 source files changed UBT's unity grouping: all five UI `.cpp` files now land in one unity blob
(`Module.ExoWorld.5.cpp`) and the anonymous-namespace helpers of `SExoInventory.cpp` and `SExoControlPanel.cpp`
(`FRect`, `WithA`, `InflateRect`, `DrawTextC`, `WrapText`, ...) collided (`error C2084` / `C2011`, >100 errors).
Fix: every UI `.cpp` anonymous namespace is now a uniquely named namespace with a `using namespace` right after it
(same pattern `SExoHud.cpp` already used with `ExoHudPrivate`):

| File | Namespace(s) |
|---|---|
| `UI/SExoHud.cpp` | `ExoHudPrivate` (already named, unchanged) |
| `UI/SExoInventory.cpp` | `ExoInventoryPrivate` |
| `UI/SExoControlPanel.cpp` | `ExoControlPanelPrivate` |
| `UI/SExoMainMenu.cpp` | `ExoMainMenuPrivate` |
| `UI/ExoUISubsystem.cpp` | `ExoUIFilePrivate` (top helpers), `ExoUIQAPrivate` (deferred QA script) |

No behaviour change; only names moved out of the anonymous namespace.

---

## 1. Mouse sensitivity setting (Settings → Controls)

* **Persisted key**: `[ExoWorld.Settings] MouseSensitivity` in `Saved/Config/WindowsEditor/GameUserSettings.ini`
  (float, default `1.0`, range `0.2 .. 3.0`). The character reads it directly (`GetMouseSensitivityCached`, Agent TOOLS).
* **`UI/ExoUISubsystem.cpp`**
  * `LoadUserSettings()`: `EnsureFloat(TEXT("MouseSensitivity"), 1.0f);` → default is written on first run.
  * `SaveUserSettings()`: clamps and writes `MouseSensitivity` to `0.2..3.0` before `GConfig->Flush(...)`, so Apply always persists a valid value.
* **`UI/SExoMainMenu.cpp`**
  * `FSettingsDraft::MouseSensitivity = 1.0f`; `ESlider::MouseSensitivity = 3`.
  * `SyncDraftFromUI()` reads `U->GetSettingFloat("MouseSensitivity", 1.0f)` clamped `0.2..3.0`.
  * `ApplySliderFromMouse()` → shared `ApplySliderValue(SliderId, T)`: `0.2 + T * 2.8`, rounded to `0.05` steps (40 steps, `0.20× .. 3.00×`).
  * `ApplyDraft()`: `U->SetSettingFloat("MouseSensitivity", Clamp(Draft.MouseSensitivity, 0.2, 3.0))` right before `U->SaveUserSettings()`.
  * `ResetDraft()`: `Draft = FSettingsDraft()` resets `MouseSensitivity` to `1.0` (as FOV / Volume / every other draft value).
    Following the existing FOV/Volume pattern, Reset only resets the **draft** (notice: «Сброшено. Нажмите «Применить», чтобы сохранить.»);
    the config value changes to `1.0` when **Apply** is pressed. (Reset therefore resets all settings to the
    `FSettingsDraft` defaults — `WindowMode=1`, `Shadow=2`, `ViewDistance=1.0`, `AA=0`, `FOV=92`, `Volume=80`, `MouseSensitivity=1.0`
    — which is the pre-existing Reset behaviour, unchanged.)
  * **Controls page layout** (`PaintSettings`, category 2): mouse sensitivity slider row at the top
    («Чувствительность мыши» / “Mouse sensitivity”, value text `2.30×`), hint line «0.20× — медленно, 1.00× — стандарт, 3.00× — быстро…»,
    divider, then the existing read-only key list (rows shrunk from 41·S to 40·S and shifted below the slider; 22 keys still fit above the footer).

### QA (scripted, via `Exo.UI.QAScript` → same code paths as mouse input)

New harmless QA hooks (ECVF_Cheat, never read by gameplay code):

* `UI/SExoMainMenu.cpp`: `Exo.UI.QASliderDrag "<sliderId>:<0..1>"` (simulates a slider drag through `ApplySliderValue`, `3` = mouse sensitivity),
  `Exo.UI.QASettingsAction "apply" | "reset"` (invokes `HandleClick(SettingsApply / SettingsReset)` — the footer button handlers).
* `UI/ExoUISubsystem.cpp` `Exo.UI.QAScript` new ops: `pause`, `resume`, `settings <cat 0..4>`, `sliderdrag <id>:<t>`,
  `settingsaction apply|reset`, `exec <cmd>` (runs a console command / Exec function once Gameplay is live; used for `ExoAxeTest`, `ExoConBuild`, `ExoLooseRocksInfo`).
  The script now also runs in the `Paused` state (previously only `Gameplay`); main-menu behaviour is unchanged (still waits for Gameplay).

Log `Saved/Logs/qa51_ui_settings.log` (script: `pause; settings 2; sliderdrag 3:0.75; … apply … reset … apply …`):

```
ExoMenu QA: slider 3 dragged to t=0.75 (MouseSensitivity draft=2.30).      -> MARK s2_dragged   ini=1
ExoMenu QA: settings action 'apply' handled (MouseSensitivity draft=2.30, stored=2.30).  -> MARK s3_applied  ini=2.29999995
ExoMenu QA: settings action 'reset' handled (MouseSensitivity draft=1.00, stored=2.30).  -> MARK s4_reset    (draft 1.00)
ExoMenu QA: settings action 'apply' handled (MouseSensitivity draft=1.00, stored=1.00).  -> MARK s5_reset_applied / s8_final  ini=1
ExoMenu QA: slider 3 dragged to t=0.4 (MouseSensitivity draft=1.30).       (0.2 + 0.4*2.8 = 1.32 -> 1.30)
ExoMenu QA: settings action 'reset' handled (MouseSensitivity draft=1.00, stored=1.00).  -> MARK s7_reset_again
ExoMenu QA: settings action 'apply' handled (MouseSensitivity draft=1.00, stored=1.00).  -> MARK s8_final    ini=1
```

**Real mouse input** (`qa51_ui_settings_mouse.log`, 1920×1080 windowed; OS cursor drag from 30% → 75% of the track with the left button held,
then real clicks on Apply / Reset / Apply at computed button centres):

```
after real drag:            ini MouseSensitivity=2.29999995 (draft 2.30)
after real Apply click:     ini MouseSensitivity=2.29999995
after real Reset click:     ini MouseSensitivity=2.29999995 (Reset only resets the draft; slider shows 1.00×)
after real Reset + Apply:   ini MouseSensitivity=1
```

Evidence: `Saved/Config/WindowsEditor/GameUserSettings.ini` (`MouseSensitivity=2.29999995` after Apply, `1` after Reset+Apply),
`Saved/Logs/qa51_ui_settings.log`, `qa51_ui_settings_mouse.log`.

Screenshots (`Docs/Screenshots/`, windowed 1936×1119):

* `stage51_ui_settings_controls.png` — Settings → Управление, slider dragged to **2.30×** (before Apply, ini still 1).
* `stage51_ui_settings_controls_applied.png` — after «Применить»: notice «Настройки применены», ini `2.29999995`.

Notes:
* `Apply` also applies the rest of the draft (resolution/window mode/view distance/shadows/AA/FOV/volume) — existing behaviour.
  Window mode was kept at `WindowMode=0` in the QA config so Apply kept the 1920×1080 window for the screenshots.
* After QA the `[ExoWorld.Settings]` block was restored to Medium defaults (`ViewDistance=0.6 ShadowQuality=0 AA=1 FOV=92 Volume=80 ResX=1920 ResY=1080 WindowMode=0 QualityPreset=1 MouseSensitivity=1`).

---

## 2. HUD progress bars (`UI/SExoHud.cpp`)

One shared widget (`PaintProgressBar`, state updated every frame in `UpdateProgressState`), only one bar at a time:

* **Tree chopping** — data: `AExoPlayerCharacter::GetAxeTarget()` (`bHit && Kind == EVegetationKind::Tree && MaxHealth > 0`),
  refreshed every tick by the character in axe mode **and** bare-hand mode. Label = `FExoVegetationSpeciesRegistry::GetDisplayName(Species)`
  («Ольха чёрная» / “Black Alder”), value = `Health / MaxHealth`, percentage = rounded `NN%`.
  Fill is orange (`ColAccentHi → ColAccent`) normally and turns red (`ColRed` text, red gradient fill) when health < 30%.
  It is visible while aiming at a tree (live update on every hit — HP 34→9→felled during QA) and fades out when the target is lost.
* **Damaged / incomplete placed block** — data: the same `ExoInteraction::Compute(PC)` result already computed for the prompt
  (`PromptInfo`, stored in `UpdatePromptState`): `Kind == UpgradeBlock && Progress01 < 0.999` → label = `Info.Target`
  («Деревянная стена» / “Wooden wall”), value = `Progress01` (`Progress / 100` from Agent TOOLS), percentage `NN%`.
  `Progress01 == 0` (aiming at a fresh 0% frame with the mallet) shows the empty track with a small dot marker at the fill start;
  `>= 99.9%` hides the bar. No red state.
* **Look**: dark-glass pill (244·S × 50·S, radius 12·S, `rgba(0.045,0.050,0.060,0.90)`, `ColBorder`, soft drop shadow),
  top row = bold label (left, ellipsized, text shadow) + bold `NN%` (right, accent / red, text shadow),
  bottom row = 220·S × 7·S rounded track (white 13%) with a horizontal-gradient rounded fill + thin glossy highlight line.
* **Placement**: `PaintInteractionPrompt` stores `LastPromptTopY` (top of the prompt pill painted this frame). The bar is drawn
  **12·S above the prompt pill** (bottom-centred), so it never overlaps the prompt regardless of prompt height (2-line chop prompt,
  3-line mallet prompt, rock pickup prompt, …). If no prompt is visible it falls back to `H − 200·S` (above the hotbar).
  At 1920×1080 with both visible: prompt pill ≈ y 833..920, bar ≈ y 783..833; hotbar y 1002..1058.
* **Fade**: `BarAlpha` moves to 0/1 with `FInterpConstantTo` at `1/0.15 s` (same as the prompt). The fade-out keeps painting the
  last stored label/value (documented in `qa51_block_shots2/05_after_click_1.png`, captured mid-fade).
* **QA preview cvar**: `Exo.UI.QABar <0..100>` (+ optional `Exo.UI.QABarLabel "<label>"`, default «Постройка» / “Construction”)
  forces the bar for screenshots; `-1` = off. Verified: `-ExecCmds=Exo.UI.QABar 66` → bar showing «Постройка 66%».

### QA — tree bar (real gameplay, `Saved/Logs/qa51_tree2.log`)

`Exo.UI.QAScript 'wait 1.5; exec ExoAxeTest; wait 0.6; exec ExoAxeTest; …'` teleported the player in front of the nearest Black Alder
(Sapling_03 #71e469, hp 34/34). One automatic hit landed before the cancel (`hp 34 → 9`, 26%), then a real left click on the
felled tree (`Felled Black Alder Sapling_03 #… hp=9 dmg=34 … wood_log +2`).

* `Docs/Screenshots/stage51_ui_progress_tree.png` — live bar **«Ольха чёрная» 26%** in the red state (health 9/34 < 30%),
  directly above the prompt pill `[ЛКМ] Срубить · Ольха чёрная`, hotbar below.

### QA — block bar (real gameplay, `Saved/Logs/qa51_blockqa2.log`)

1. `Exo.UI.QAScript` → `exec ExoConBuild wood_wall` (build mode, orange hologram preview).
2. Real LMB click → `Con: PlaceBlock created structure=1 'wood_wall' … rot=(P0,Y45,R-0) frameCost=1` (standing frame on flat ground, ≈4 m ahead).
3. Real RMB click → build mode off. Screenshot-driven aim (centroid of the orange unbuilt frame) + walk `W` 260 ms to get within mallet reach (320 cm).
4. Real LMB clicks with the mallet (passive tool):

```
Con: UpgradeBlock structure=1 block=0 'wood_wall' progress 0->25 (player 256).
Con: UpgradeBlock structure=1 block=0 'wood_wall' progress 25->50 (player 256).
Con: UpgradeBlock structure=1 block=0 'wood_wall' progress 50->75 (player 256).
Con: UpgradeBlock complete structure=1 block=0 'wood_wall' progress 75->100 (player 256).
```

* `Docs/Screenshots/stage51_ui_progress_block.png` — real mallet swing, frame at **25%**, bar **«Деревянная стена» 25%**
  above the prompt `[ЛКМ] Построить · Деревянная стена · Киянка · 25%`.
* `Docs/Screenshots/stage51_ui_progress_block_0pct.png` — the fresh frame at **0%**: bar «Деревянная стена» 0% (empty track + dot marker)
  above the prompt «Киянка · 0%».

Limitations: no real in-game capture of the tree bar in the orange (≥ 30%) state on a large tree — `ExoAxeTest` picked the
nearest sapling (34 HP, two hits: 100%→26%→felled), so the real tree capture shows the red < 30% state; the orange fill is visible
in the block bar capture and in the `Exo.UI.QABar 66` preview. The red state is `Health/MaxHealth < 0.30` only.

---

## 3. `PickRock` interaction prompt label (`UI/SExoHud.cpp`)

`UpdatePromptState()` switch on `EExoInteractKind` now has:

```cpp
// Stage 5.1: loose rock [F] "Подобрать" / "Pick up" (Info.Action / Info.Target / Info.SubTarget filled by
// ExoInteraction → UExoLooseRockSubsystem::FindRockTarget; key badge comes from Info.KeyLabel "F").
case EExoInteractKind::PickRock: Action = Info.Action.IsEmpty() ? EXOLOC("Подобрать", "Pick up") : Info.Action; break;
```

Key badge: `Info.KeyLabel` (`"F"`; empty → `"F"`), target `Info.Target` («Камень» / “Stone”), optional `Info.SubTarget` renders as the third line.
Existing kinds (Pickup / Drink / UpgradeBlock / UseBlock / HarvestLog / ChopTree / MineTerrain) are unchanged.
Agent TOOLS' `ExoInteraction::Compute` fills `Kind = PickRock` (+ fallbacks for key/action/target) and `Execute` routes to
`UExoLooseRockSubsystem::RequestPickRock`.

QA note: the branch is compiled and wired; I did not produce a separate own screenshot of the rock prompt in isolation
(optional item) — the loose-rock hover highlight itself is covered by Agent ROCKS' `stage51_rocks_highlight_prompt.png`
(taken against this build's HUD). A quick standalone check: aim at a highlighted loose rock within reach → prompt
`[F] Подобрать · Камень`.

---

## 4. Drill item icons (`UI/ExoUIStyle.h/.cpp`)

Agent TOOLS registers the four drill items with `IconId`s `tool_drill_1..4` (`tool_borer`, `tool_widebore`, `tool_tunnel`, `tool_directional`).
Hotbar, inventory grid/details, craft list, control-panel recipe pickers and the first-person blueprint icon all use
`ExoUI::DrawItemIcon(IconId, …)` → they pick the new icons up automatically (tooltips/names/descriptions come from `ExoItems`).

* **Atlas cells** (procedural 8×6 atlas, the four remaining cells 44..47 of row 5; the atlas size is unchanged):
  * `tool_drill_1` — **Pulse Borer**: compact pistol-style borer, grip with band, tapered bit + pulse ring — **orange** accent.
  * `tool_drill_2` — **Wide Bore**: wider body, fore-grip, cyan collar, flared cutter head — **cyan** accent.
  * `tool_drill_3` — **Tunnel Cutter**: heavy body, top handle, hazard bars, twin prongs + centre tooth — **yellow** accent.
  * `tool_drill_4` — **Directional Drill**: rear fins/thruster, elongated body, long probe, chevrons — **violet** accent.
  * Each cell has its own full palette (steel + dark grip + accent). `DrawItemIcon` therefore ignores the registry `Tint`
    for `tool_drill_*` ids (draws them untinted) so the tier accents stay vivid; other items keep the normal tint multiplication.
* **Vector fallback** `DrawIcon("tool_drill_1".."tool_drill_4")`: `DrawDrillGlyph(P, Tier)` — monochrome line-art drill
  (compact bit / flared head / top handle + prongs / rear fins + probe), used when `DrawIcon` is called directly.
* `ExoUIStyle.h` docs updated with the new ids.

QA (`Saved/Logs/qa51_drills.log`, `qa51_craft_tools.log`): `Exo.UI.QAInvScript 'give tool_borer:1; give tool_widebore:1;
give tool_tunnel:1; give tool_directional:1; open 0; …'` then the Craft tab with a real click on the «Инструменты» filter chip.

* `Docs/Screenshots/stage51_ui_drill_icons_inventory.png` — inventory with the 4 drills (orange / cyan / yellow / violet glyphs)
  and HUD hotbar slots 6–8 auto-filled with the first three drills (category Tool).
* `Docs/Screenshots/stage51_ui_drill_icons_craft.png` — Craft → «Инструменты»: «Пульсовый бур», «Широкий бур», «Тоннельный бур»,
  «Направленный бур» with their icons next to Киянка / Топор / Кирка.

---

## 5. Files changed

| File | Changes |
|---|---|
| `Source/ExoWorld/UI/ExoUISubsystem.h` | unchanged (no new public API needed) |
| `Source/ExoWorld/UI/ExoUISubsystem.cpp` | `EnsureFloat("MouseSensitivity", 1.0)`; clamp+write in `SaveUserSettings`; QA script: `Paused` allowed, ops `pause`, `resume`, `settings <cat>` (via console variable), `sliderdrag`, `settingsaction`, `exec`; named namespaces |
| `Source/ExoWorld/UI/SExoMainMenu.cpp` | `ESlider::MouseSensitivity`, `FSettingsDraft::MouseSensitivity`, `SyncDraftFromUI`, `ApplySliderValue` (shared by mouse + QA hook), `ApplyDraft` writes `MouseSensitivity`, Controls page slider row + hint, key list shifted, QA cvars `Exo.UI.QASliderDrag` / `Exo.UI.QASettingsAction`, named namespace |
| `Source/ExoWorld/UI/SExoHud.cpp` | QA cvars `Exo.UI.QABar` / `Exo.UI.QABarLabel`; `PromptInfo` + `LastPromptTopY`; `PickRock` prompt case; `UpdateProgressState` + `PaintProgressBar` (tree + block bars, fade); header comment |
| `Source/ExoWorld/UI/ExoUIStyle.h/.cpp` | 4 drill atlas cells (`DrawDrillCell`), `DrawDrillGlyph` vector fallback, untinted drill draw in `DrawItemIcon`, doc comments |
| `Source/ExoWorld/UI/SExoInventory.cpp`, `UI/SExoControlPanel.cpp` | only the anonymous → named namespace rename (unity build collision fix), no logic change |

Not touched: `Character/*`, `Stage4/ExoItemRegistry.*`, `Stage4/ExoInteraction.*`, `Rocks/*`, tests.

## 6. QA artifacts

* Screenshots (`Docs/Screenshots/`): `stage51_ui_settings_controls.png`, `stage51_ui_settings_controls_applied.png`,
  `stage51_ui_progress_tree.png`, `stage51_ui_progress_block.png`, `stage51_ui_progress_block_0pct.png`,
  `stage51_ui_drill_icons_inventory.png`, `stage51_ui_drill_icons_craft.png`.
* Logs (`Saved/Logs/`): `qa51_ui_settings.log`, `qa51_ui_settings_mouse.log`, `qa51_tree2.log`, `qa51_blockqa2.log`,
  `qa51_drills.log`, `qa51_craft_tools.log`, `qa51_qabar.log`, `qa51_rocksui.log` (nearest-rock info).
* Driver scripts (temporary, `C:\Users\vital\AppData\Local\Temp\opencode\`): `qa51_settings.py`, `qa51_settings_mouse.py`,
  `qa51_tree.py`, `qa51_block2.py`, `qa51_marks.py`, `qa51_launch.py`, `qa51_act.py`, `qa51_craft_tools.py`.

### Notes / limitations

* Parallel QA instances share `Saved/Config/WindowsEditor/GameUserSettings.ini`; another instance flushing its config can transiently
  overwrite the file. The authoritative evidence for persistence is the `ExoMenu QA` log (`stored=2.30` after Apply, `stored=1.00` after Reset+Apply)
  plus the ini values read right after Apply in the log above.
* Reset on the Settings page resets the whole draft to defaults and only takes effect after Apply (existing FOV/Volume pattern);
  it is not an immediate write.
* `Exo.UI.QASettingsCat` is read by `SExoMainMenu::PaintSettings` every frame via `FindConsoleVariable` (pre-existing code) —
  UE logs a one-time “Performance warning … 500 FindConsoleObject() calls” while the Settings page stays open; harmless.
* The ini was restored to Medium defaults after QA; no editor/game process from this work is left running.
