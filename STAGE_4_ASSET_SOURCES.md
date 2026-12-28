# STAGE 4 — источники ассетов (интерфейс, Light Foliage, Black Alder, вода v4)

Stage 4 добавляет интерфейс, систему предметов/крафта/строительства, новую растительность на паках пользователя и
улучшенную воду. Все сторонние паки — **собственность пользователя**, лежат в `Content/` локально, не изменяются
пайплайном и **исключены из публичного git** (`.gitignore`): `Content/Light_Foliage/`, `Content/BlackAlder/`,
`Content/MSPresets/`, `Content/Frostscape/`, `Content/FogArea/`, `Content/PebblesStonePack/`, а также производные
текстуры Frostscape (`Content/Textures/Vegetation/Frostscape/`, `SourceArt/Vegetation/FrostscapeDerived/`).

## 1. Паки пользователя, задействованные в Stage 4

| Пак | Где лежит | Что используется | Лицензия / распространение |
|---|---|---|---|
| **Light Foliage** | `Content/Light_Foliage/` (меши `SM_Grass_01..08`, `SM_Bush_01..05`, `SM_Shrub_01..02`, `SM_Flowers_01`, `SM_Rock_01..08`; материалы `MI_*`; мастер `M_Master_Foliage`; текстуры ≤2K) | вся трава, кусты, папоротники-кусты и цветы (вместо наших процедурных пучков и Frostscape-папоротников); ветер — через параметры `WindPower/WindSpeed` мастера пака | добавлен пользователем; локально, не в git |
| **European Black Alder** | `Content/BlackAlder/` (8.2 ГБ: `Geometry/SimpleWind|PivotPainter/SM_BlackAlder_{Forest_01..09, Field_01..05, Sapling_01..06, Seedling_01..02}`, `Materials/SimpleWind|PivotPainter|Impostor`, `Foliage/...`, `Textures/...` 4K–8K) | все деревья: SimpleWind-меши `Forest_*`/`Field_*`/`Sapling_*` (20 вариантов) + успокоенные производные MI; PivotPainter-двойники и Impostor-билборды не используются | добавлен пользователем; локально, не в git; в cook входят только `Geometry/SimpleWind`, `Materials/SimpleWind`, `Foliage/SimpleWind` |
| **MSPresets** (Megaplant presets) | `Content/MSPresets/` (27.5 МБ: мастер `MA_Foliage`, `MPC_GlobalFoliageActor` и др.) | мастер-материал и MPC, от которых зависят материалы Black Alder (SimpleWind) | добавлен пользователем; локально, не в git |

Для Black Alder созданы **наши производные MI** (не изменяют пак): `Content/Trees/MI_Alder_{Tileable,Decoration,TwoSided,Sapling}_Calm.uasset`
(скрипт `Scripts/vegetation/build_alder_assets.py`) — те же текстуры/вид пака, но спокойные параметры ветра
(`Wind Animation Strength`, MPC `MPC_GlobalFoliageActor` управляется из `Trees/ExoTreeMaterials.cpp`/`ExoTreeSubsystem`).
Для Light Foliage созданы 50 MI под `/Game/Vegetation/LF/` (`MI_LF_Grass_01..08`, `MI_LF_Dry_Grass_*`, `MI_LF_Bush_*`,
`MI_LF_Shrub`, `MI_LF_Branch`, `MI_LF_Flower_*`, + `_Far` без SSS/WPO) скриптом `Scripts/vegetation/build_light_foliage_assets.py`
(отчёт `SourceArt/LightFoliage/light_foliage_build_report.json`).

## 2. Наши ассеты (CC0 / оригинальные, в git)

| Что | Где | Скрипт |
|---|---|---|
| Звуки воды: 10 WAV 44.1 кГц/16 бит (ручей, волны озера, 3 крика лягушек, водопад, под водой, всплеск, давление) | `SourceArt/Water/Audio/` → `Content/Audio/Water/` (`SoundWave`) | `Scripts/water/synthesize_water_audio.py`, `build_water_audio_assets.py`, `run_water_audio.ps1` |
| Текстуры воды v4 (две карты нормалей, пена, детали) | `SourceArt/Water/` → `Content/Water/Textures/` | `Scripts/water/gen_water_textures.py` |
| Материал воды `M_ExoWater` + `MI_Water_{Lake,River,Waterfall}` | `Content/Water/` | `Scripts/water/build_water_assets.py` |
| Процедурные ассеты Stage 1–3.1 (тёрф, звуки растительности, ранее — трава/деревья) остаются в репозитории; старые меши травы/деревьев больше не спавнятся | `Content/Meshes/Vegetation`, `Content/Materials/Vegetation` | `Scripts/vegetation/*`, `Scripts/import_assets.py` |
| UI: иконки, фон, шрифты | рисуются процедурно в C++ (`UI/ExoUIStyle.cpp`: векторные иконки + атлас 1024×512 иконок предметов, системный Roboto с кириллицей) | — (не требует внешних ассетов) |

## 3. Лицензии

- Паки **Light Foliage**, **Black Alder**, **MSPresets**, а также ранее добавленные **Frostscape**, **FogArea**,
  **PebblesStonePack** используются в рамках приобретённых пользователем лицензий и не распространяются отдельно от
  проекта; в публичный репозиторий не входят.
- Синтезированные звуки и процедурные текстуры/меши ExoWorld — CC0 1.0.
- Код проекта — BSD-3-Clause (`LICENSE`).
