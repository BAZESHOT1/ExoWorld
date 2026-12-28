# STAGE 3 ASSET SOURCES — вода, туман, мокрая земля, звуки

Stage 3 использует **уже имеющиеся в проекте лицензированные паки пользователя** и **собственные процедурные (CC0) ассеты**; ничего постороннего с неясной лицензией не добавлено.

## 1. Паки пользователя (в `Content/`, read-only для пайплайна)

| Пак | Где лежит | Что используется в Stage 3 | Лицензия |
|---|---|---|---|
| **FogArea** (анимированный локальный туман) | `Content/FogArea/` (`Blueprints/BP_FogArea`, `Materials/M_FogArea` + `MI_FogArea_*`, `Data/S_FogArea*`, `Textures/*`) | `AExoWaterAtmosphere` спавнит/настраивает `BP_FogArea` (или его материалы) над озёрами и водопадами: низкий анимированный туман над водой | пак добавлен пользователем в проект (используется по его лицензии, файлы пака не изменяются и не перераспространяются) |
| **PebblesStonePack** («PBR Wet Stony Grassland Material Pack») | `Content/PebblesStonePack/` (`Textures/T_Grass_4K_{Albedo,Normal,Roughness,AO,Displacement}`, `Materials/M_Pebbles`, `MI_Pebbles_Inst`) | turf-слой земли в `M_ExoMaster` (4K-текстуры травянистого влажного грунта: густая трава на поверхности + мокрый блеск по `UV2`) | пак добавлен пользователем (используется по его лицензии) |
| **Frostscape** (CropCraft Studios) | `Content/Frostscape/` | хвойные Hemlock, папоротники/кусты, трава, `T_GroundGrass` (fallback turf), `MPC_GlobalWind`/`MPC_Season`. С Stage 3.1 листья/кора Hemlock, папоротников и кустов рендерятся **нашими** материалами `MI_Foliage_hemlock/fern/bush`, `MI_Bark_hemlock/bush` (наша спокойная ветровая анимация `M_ExoTreeFoliage/M_ExoTreeBark`); родные материалы пака остаются только в слоте `Snow` и выключены по ветру (`MPC_GlobalWind Strength=0`) | платный пак, приобретён пользователем; только для использования в проекте |

> Файлы паков не копируются в `SourceArt`/`Content/Water` и не модифицируются. При упаковке `.exe` (cook) они входят в сборку как обычный контент проекта.

**Производные текстуры из Frostscape (Stage 3.1, для нашей анимации):** `Scripts/vegetation/make_frostscape_derived_textures.py` собирает из тайлов пака 10 PNG 2048² в `SourceArt/Vegetation/FrostscapeDerived/` → `/Game/Textures/Vegetation/Frostscape/`: `T_FS_HemlockLeaves_D` (RGB BaseColor + A из `ORSSA.A` — маска прозрачности), `_N`, `_ARM`; `T_FS_HemlockBark_D/_N/_ARM/_H`; `T_FS_VegAtlas_D` (RGB + A), `_N`, `_ARM` (атлас папоротников/кустов). Сырые 4K-экспорты пака в репозиторий не попадают (способ экспорта описан в шапке скрипта); производные используются только вместе с паком и исключены из публичного git через `.gitignore` (`Content/Textures/Vegetation/Frostscape/`, `SourceArt/Vegetation/FrostscapeDerived/`), как и `Content/Frostscape/`.

## 2. Вода — собственные процедурные ассеты (CC0, автор ExoWorld)

`Scripts/water/build_water_assets.py` (numpy) генерирует тайлящиеся текстуры в `SourceArt/Water/` и импортирует их в `/Game/Water/Textures/`:

| Файл | Назначение |
|---|---|
| `T_WaterNormal_A.png`, `T_WaterNormal_B.png` | две тайлящиеся карты нормалей волн (сумма синусоид/ФФТ-подобный спектр, разные масштабы и направления) для двухслойного flow-map в `M_ExoWater` |
| `T_WaterFoam.png` | тайлящаяся маска пены/белой воды (порог шума + ячейки) для берегов, быстрин и водопадов |
| `T_WaterDetail.png` | мелкая рябь/каустическая вариация для бликов и подводных бликов (опционально) |

Материалы: `/Game/Water/M_ExoWater` + инстансы `MI_Water_Lake`, `MI_Water_River`, `MI_Water_Waterfall` (создаются скриптом, компиляция проверяется `-AllowCommandletRendering`).

## 3. Звуки воды

**Stage 3.1 — звуки воды добавлены (собственный синтез, CC0, без внешних сэмплов).** `Scripts/water/synthesize_water_audio.py` (numpy, 44.1 кГц / 16 бит / моно, круговой синтез для бесшовных лупов) → 10 WAV в `SourceArt/Water/Audio/` + `audio_manifest.json` (RMS/peak/спектр/`loop_health`, лицензия CC0 1.0):

| Файл | Длительность | Назначение |
|---|---|---|
| `S_Water_Stream_Loop` | 7.0 с, луп | журчание ручья/небольшие волны у рек и ручьёв (полосовой шум 250–3500 Гц + пузырьковые блипы) |
| `S_Water_LakeWaves_Loop` | 8.0 с, луп | мягкие волны у озёр (прибой 0.25/0.375 Гц + всплески) |
| `S_Frog_Croak_1..3` | 0.62 / 0.80 / 1.04 с | тихие лягушки у озёр (плюс бонусный луп `S_Water_Frogs` 12 с) |
| `S_Water_Fall_Loop` | 6.0 с, луп | рёв водопада (80–5000 Гц + турбулентность) |
| `S_Water_Underwater_Loop` | 8.0 с, луп | приглушённая подводная атмосфера (40–300 Гц + пузырьки) |
| `S_Water_Dive_Splash` | 1.32 с | всплеск при погружении |
| `S_Water_EarPressure_Loop` | 6.0 с, луп | давление в ушах (рокот 35–110 Гц + тихий тиннитус 3.3–4.6 кГц) |

Импорт: `Scripts/water/build_water_audio_assets.py` (через `Scripts/water/run_water_audio.ps1`) → `/Game/Audio/Water/S_Water_*` и `S_Frog_Croak_*` (`SoundWave`, `looping=true` у 6 лупов, 10/10, отчёт `SourceArt/Water/Audio/import_report.json`). Рантайм: `UExoWaterAudioSubsystem` (`Source/ExoWorld/Water/ExoWaterAudio.*`), детали в `WATER_AUDIO.md`. Тембр не прослушивался (проверены синтез/уровни/бесшовность/импорт/логика). Внешние CC0-источники (Freesound и т. п.) не понадобились.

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

## Stage 4 addendum (Agent LF) - Light Foliage and Black Alder packs

- Content/Light_Foliage (Light Foliage pack) and Content/BlackAlder (Black Alder trees pack) are
  user-provided paid packs (not public asset stores, not CC0). They are NOT redistributed with the
  repository: both folders are read-only, git-ignored and must be installed locally under Content/.
- Content/Vegetation/LF (derived MaterialInstanceConstants built by
  Scripts/vegetation/build_light_foliage_assets.py) only references pack master/textures; no pack
  textures or meshes are copied, modified or committed. SourceArt/LightFoliage/ holds the small JSON
  build report of the derived MIs.
- Light Foliage is used for all grass, shrub, bush and decorative flower visuals; Black Alder is used
  for all trees (Agent ALDER, Source/ExoWorld/Trees). Old procedural grass clumps, Frostscape
  hemlock/fern/bush meshes and old tree materials are no longer spawned by the vegetation subsystem.
