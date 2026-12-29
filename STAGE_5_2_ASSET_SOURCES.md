# STAGE 5.1 / 5.2 — источники ассетов

## 1. Собственные процедурные ассеты (CC0, в git)

Все модели/текстуры/материалы Stage 5.1/5.2 (кроме Survival Character) сгенерированы нашими скриптами
(numpy/PIL → glTF 2.0 / PNG → импорт в UE 5.9 Python).

| Что | Скрипты | Исходники | Контент UE |
|---|---|---|---|
| 16 компонентов (`steel_plate, gear, wire, circuit, motor, metal_pipe, metal_grid, copper_coil, bearing, fasteners, servo_drive, energy_cell, composite_plate, philonite_core, gyro_stabilizer, ion_thruster`), 504–2796 тр. | `Scripts/stage52/gen_stage52_components.py`, `gen_stage52_textures.py`, `run_import.ps1` | `SourceArt/Stage52/Generated/Components`, `SourceArt/Stage52/Textures` | `/Game/Components/Meshes/SM_Comp_*`, `/Game/Components/Materials` (`M_Comp_PBR` + 19 MI), `/Game/Components/Textures` (12) |
| 10 блоков: `SM_Con_iron_sheathing`, `SM_Con_iron_frame`, `SM_Con_pipe_corner`, `SM_Con_pipe_t`, `SM_Con_pipe_x`, `SM_Con_pipe_corner_t`, `SM_Con_wind_turbine`, `SM_Con_wind_turbine_rotor`, `SM_Con_assembler_advanced`, `SM_Con_base_panel` | `Scripts/stage52/gen_stage52_blocks.py`, `gen_stage52_textures.py`, `run_import.ps1` | `SourceArt/Stage52/Generated/Blocks` | `/Game/Construction/Meshes/*` (новые файлы), `MI_Con_Concrete`, `T_Con_Concrete_{D,N,ORM}` (`/Game/Construction/Materials/Textures`) |
| `SM_Comp_*` / `SM_Con_*` контроль качества | `Scripts/stage52/verify_stage52_assets.py`, `render_stage52_preview.py` | `Scripts/stage52/{import,verify}_report.json`, `SourceArt/Stage52/qa_*_contact_sheet.png` | — |
| 5 камней `SM_LooseRock_1..5` (320 тр.), `M_Rock_PBR`, `MI_Rock_StoneA..E/Moss/Soil`, `M_RockHighlight`, 9 текстур | `Scripts/rocks/gen_loose_rocks.py`, `gen_rock_textures.py`, `import_rocks.py`, `update_highlight_material.py` | `SourceArt/Rocks/{Generated,Textures}` | `/Game/Rocks/{Meshes,Materials,Textures}` |
| Туман: `SM_MistPuff` (24×14 эллипсоид, 672 тр.), `T_MistNoise` (512²), `M_MistSoft` (Unlit/Translucent/TwoSided/DepthFade) | `Scripts/mist/gen_mist_assets.py`, `build_mist_assets.py` | `SourceArt/Mist/*` | `/Game/Water/Mist/*` |
| Предметы в руке (Stage 5.1): `SM_Item_*` (ягоды, гриб, бревно, доска, палка, каркас, камень, волокно, гвоздь, провод, схема, мотор, шестерня, пластина, воды, куча, слиток, руда, рука-fallback) + `M_Char_*` | `Scripts/character/*` | `SourceArt/Characters/*` | `/Game/Characters/Items`, `/Game/Characters/Materials` |

Импорт Stage 5.2: `Scripts/stage52/run_import.ps1` → 15 текстур, 26 мешей, 20 MI, 0 ошибок/предупреждений; повторный запуск идемпотентен. Проверка: `26/26 meshes OK, 20/20 MIs OK` (`Scripts/stage52/verify_report.json`).

## 2. Сторонние паки пользователя (в публичный git НЕ входят, `.gitignore`)

- **Survival Character** (Arberry, Fab, Standard License; добавлен пользователем в `Content/Survival_Character/`): `SK_Survival_Character` + `SKEL_Survival_Character`, модульные части, 11 PBR-материалов/103 текстуры (4K–8K), демо-анимации `Demo/.../Manny/MM_Idle, MM_Walk_Fwd, MM_Walk_InPlace, MM_Run_Fwd, MM_Jump, MM_Fall_Loop, MM_Land, MM_T_Pose` (уже на скелете `SKEL_Survival_Character`). Используется: третье лицо (модель + анимации), первое лицо (правая рука персонажа). Файлы пака и производные от них не перераспространяются; для сборки пак должен лежать локально. Каталоги `Content/Survival_Character/`, `Content/__ExternalActors__/`, `Content/__ExternalObjects__/` — в `.gitignore`.
- Ранее добавленные паки пользователя (см. `STAGE_4_ASSET_SOURCES.md`, `STAGE_5_ASSET_SOURCES.md`): `Content/Frostscape`, `Content/FogArea` (опционально, `Exo.Water.MistMode 2`), `Content/PebblesStonePack`, `Content/Light_Foliage`, `Content/BlackAlder`, `Content/MSPresets` — read-only, в git не входят.

## 3. Лицензии

- Процедурные модели/текстуры/материалы Stage 5.1/5.2 (кроме Survival Character) — оригинальные, CC0 1.0 (автор ExoWorld).
- Код проекта — BSD-3-Clause (`LICENSE`).
