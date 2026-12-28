# STAGE 3 ASSET SOURCES — вода, туман, мокрая земля, звуки

Stage 3 использует **уже имеющиеся в проекте лицензированные паки пользователя** и **собственные процедурные (CC0) ассеты**; ничего постороннего с неясной лицензией не добавлено.

## 1. Паки пользователя (в `Content/`, read-only для пайплайна)

| Пак | Где лежит | Что используется в Stage 3 | Лицензия |
|---|---|---|---|
| **FogArea** (анимированный локальный туман) | `Content/FogArea/` (`Blueprints/BP_FogArea`, `Materials/M_FogArea` + `MI_FogArea_*`, `Data/S_FogArea*`, `Textures/*`) | `AExoWaterAtmosphere` спавнит/настраивает `BP_FogArea` (или его материалы) над озёрами и водопадами: низкий анимированный туман над водой | пак добавлен пользователем в проект (используется по его лицензии, файлы пака не изменяются и не перераспространяются) |
| **PebblesStonePack** («PBR Wet Stony Grassland Material Pack») | `Content/PebblesStonePack/` (`Textures/T_Grass_4K_{Albedo,Normal,Roughness,AO,Displacement}`, `Materials/M_Pebbles`, `MI_Pebbles_Inst`) | turf-слой земли в `M_ExoMaster` (4K-текстуры травянистого влажного грунта: густая трава на поверхности + мокрый блеск по `UV2`) | пак добавлен пользователем (используется по его лицензии) |
| **Frostscape** (CropCraft Studios) | `Content/Frostscape/` | без изменений: хвойные Hemlock, папоротники/кусты, трава, `T_GroundGrass` (fallback turf), `MPC_GlobalWind`/`MPC_Season` | платный пак, приобретён пользователем; только для использования в проекте |

> Файлы паков не копируются в `SourceArt`/`Content/Water` и не модифицируются. При упаковке `.exe` (cook) они входят в сборку как обычный контент проекта.

## 2. Вода — собственные процедурные ассеты (CC0, автор ExoWorld)

`Scripts/water/build_water_assets.py` (numpy) генерирует тайлящиеся текстуры в `SourceArt/Water/` и импортирует их в `/Game/Water/Textures/`:

| Файл | Назначение |
|---|---|
| `T_WaterNormal_A.png`, `T_WaterNormal_B.png` | две тайлящиеся карты нормалей волн (сумма синусоид/ФФТ-подобный спектр, разные масштабы и направления) для двухслойного flow-map в `M_ExoWater` |
| `T_WaterFoam.png` | тайлящаяся маска пены/белой воды (порог шума + ячейки) для берегов, быстрин и водопадов |
| `T_WaterDetail.png` | мелкая рябь/каустическая вариация для бликов и подводных бликов (опционально) |

Материалы: `/Game/Water/M_ExoWater` + инстансы `MI_Water_Lake`, `MI_Water_River`, `MI_Water_Waterfall` (создаются скриптом, компиляция проверяется `-AllowCommandletRendering`).

## 3. Звуки воды

- В Stage 3 звуковое сопровождение воды **не добавлялось как внешние сэмплы**: в проекте уже есть синтезированные CC0-звуки растительности (`SourceArt/Vegetation/Audio`, `Scripts/vegetation/synthesize_vegetation_audio.py`). Для воды предусмотрены точки подключения (`UExoWaterSubsystem` / `AExoWaterAtmosphere` → события у водопадов/озёр) и рекомендованные CC0-источники для будущего наполнения:
  - **Freesound (CC0-фильтр)** — записи ручьёв, водопадов, капель (только лицензия CC0/Public Domain);
  - **Poly Haven** — только текстуры/HDRI (CC0); звуков не содержит;
  - **ambientCG** — PBR-материалы (CC0).
- Причина: синтез реалистичного шума воды (широкополосный шум с динамическим фильтром по скорости потока) можно добавить процедурно в `synthesize_vegetation_audio.py` без внешних файлов — оставлено на этап звуковой доводки; архитектура (события потока/водопада) готова.

## 4. CC0-кандидаты из интернета (найдены, но не понадобились)

| Источник | Ассет | Лицензия | Комментарий |
|---|---|---|---|
| ambientCG | `Water002` (нормали/рябь), `Ground037/054` (мокрый грунт), `Ground080` (песок) | CC0 1.0 | ссылка: https://ambientcg.com/view?id=Water002 , https://ambientcg.com/list?q=water — можно заменить процедурные нормали на 2K/4K тайлы без изменения кода (параметры `NormalA/B` в `MI_Water_*`) |
| Poly Haven | текстуры `water`/`coast` (CC0), HDRI неба | CC0 1.0 | https://polyhaven.com/textures — резерв для отражений/ряби |
| Fab / Quixel Megascans | Water/Shoreline декали, скалы, мокрая земля | Fab Standard License (не CC0) | требуют аккаунт Epic и иной лицензии; в проект не добавлялись (аналогично Stage 2, см. `STAGE_2_ASSET_SOURCES.md` §8) |

Проверка лицензий: CC0-источники (ambientCG/Poly Haven) не требуют атрибуции и допускают коммерческое использование; паки пользователя используются в рамках приобретённых лицензий без перераспространения отдельно от проекта.

## 5. Прочее

- Мокрые поверхности растительности/камней: визуал достигается шейдерами `M_ExoMaster` (UV2) и `M_ExoWater` (пена/глубина), отдельных текстур не требует.
- Туман/дымка у воды: `FogArea` (пак пользователя) + существующий `ExponentialHeightFog`/Lumen volumetric fog в `ExoWorldEnvironment`.
- Аудио-манифест Stage 2 (`SourceArt/Vegetation/Audio/audio_manifest.json`) не изменялся.
