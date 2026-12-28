# STAGE 3 AUDIT — Вода (ExoWorld Water Engine)

Аудит выполнен до начала реализации Stage 3 (после завершения Stage 1, 2 и 2.5). Фактическое состояние проверено по исходникам, документации и логам сборки/самотеста.

## 1. Текущее состояние проекта

- **Движок/язык**: Unreal Engine 5.9, один C++ модуль `ExoWorld` (`Source/ExoWorld`, UBT). **Rust Core в проекте отсутствует** — вся детерминированная логика мира уже на C++ и выполняется в фоновых задачах чанков; для воды создавать параллельный Rust-слой нецелесообразно (см. §3).
- **Мир**: бесконечный, детерминированный по `WorldSeed` (`FExoWorldGenerator`), SDF+material воксели 1 м (чанк 32³, grid (Cells+3)³ с ghost-слоем), Surface Nets/QEF, LOD 0..3, стриминг вокруг игрока (`UExoChunkSubsystem`, фоновые `FExoChunkBuildTask`, `FExoChunkBuildJobResult`), копание (`FExoDigOp`, только вычитание — воздуха становится больше), обвалы (`FExoStabilitySolver`), сохранение дельт (v4: `c_*.exod` + `v_*.exov`), сеть (менеджер + RPC + батчи, `OpLog`/`VegEventLog`).
- **Растительность (Stage 2/2.5)**: 13 видов, генерация в том же чанк-джобе (`FExoVegetationGenerator`), HISM-визуалы одним `AExoVegetationWorldActor`, `AExoTreeActor` (рубка/падение/посадка на рельеф), ветер `UExoWindSubsystem` → `MPC_ExoWind` + `MPC_GlobalWind` (Frostscape), ассеты: Frostscape (Hemlock/папоротники/кусты/трава, 4K, read-only `Content/Frostscape`), процедурные лиственные (Nanite), процедурная геометрия/звуки.
- **Земля**: `ExoTurfField` → `UV1=(Green,Dry)`, `M_ExoMaster` (статические свитчи, 7–15 сэмплов) с turf-слоем Frostscape `T_GroundGrass`, parallax/cavity/макро-вариация; рендер: 100% native, TSR+Sharpen, Lumen GI/reflections, VSM, 65–71 FPS на 1280×720 (RTX 2070 SUPER).
- **Новые паки пользователя (лежат в `Content/`, не изменяются пайплайном)**: `Content/Frostscape` (лицензированный платный пак), `Content/FogArea` (Blueprint `BP_FogArea` + материалы/данные тумана), `Content/PebblesStonePack` (PBR Wet Stony Grassland: `T_Grass_4K_*`, `M_Pebbles`/`MI_Pebbles_Inst`).
- **Документация**: README, ARCHITECTURE, ROADMAP, ~20 профильных документов Stage 1–2.5. Самотест: 63 проверки, 0 ошибок; сборка Editor/Game успешна; `ExoAxeTest` и перезагрузка сохранения проверены вживую.

## 2. Существующие интерфейсы, важные для воды

| Интерфейс | Где | Что даёт воде |
|---|---|---|
| `FExoWorldGenerator` (`GetHeightCm`, `SampleSurface`, `GenerateChunk`, `SampleField`, `FindSpawnPointCm`) | `WorldGen/ExoWorldGenerator.h` | базовый рельеф/высоты для гидрологии, точка врезки `CarveSdfCm` при генерации чанка, выбор спавна вне воды |
| `UExoChunkSubsystem` (`IsWorldInitialized`, `GetWorldSeed`, `GetTerrainHeightCm`, `GetMaterialAtWorldCm`, `SampleLoadedSdfCm`, `FindLoadedChunkData`, `ApplyDigOp`, `ApplyRemoteBatch`, `ApplyJobResult`, `RemoveUndesiredChunks`, `GetPersistence`, `InitializeWorld/ShutdownWorld`) | `World/ExoChunkSubsystem.h` | источник истины по твёрдости/рельефу для симуляции, события загрузки/выгрузки чанков и правок рельефа |
| `AExoWorldManager` (`InitializeWorld`, `InitializeAuthoritative/AsClient`, `SubmitVegetationEvents`, `HandleVegSyncRequest`, `ApplyClientVegBatch`, `SaveVegDirty`, `FlushNetQueues`, `Tick`, `SaveNow`, `RegenerateWorld`, `GetDebrisField`) | `World/ExoWorldManager.h` | паттерн журнала событий/sequence/сети/сохранения/автосейва; владелец `AExoDebrisField` |
| `AExoPlayerController` (RPC `Server_Request*`, `Client_Receive*`, `Tick`-синк, консольные `Exo*`, `ExoDebugView 0..8`) | `Character/ExoPlayerController.h` | паттерн RPC/синка/консоли/отладочного вида |
| `FExoWorldPersistence` v4 (`world.exom`, `c_*.exod`, `v_*.exov`, `Open/Save/Load/Delete/List`, `CurrentVersion=4`) | `Persistence/ExoWorldPersistence.h` | расширение до v5 с `w_*.exow` для водных дельт |
| `FExoMeshSection` (`UV0`, `UV1=(Green,Dry)`, `Colors`, `Normals`, `Tangents`), `UExoChunkMeshComponent` | `Voxel/ExoMeshTypes.h`, `Voxel/ExoChunkMeshComponent.*` | добавление `UV2=(Wetness, Submersion)` для мокрого шейдера земли |
| `UExoVegetationSubsystem` (`OnChunkReady/Unloading`, `OnTerrainEditedAuthoritative`, `LoadedPlants`, `BuildChunkVisuals`, `Remove*VisualsById`, `GetStats`) | `Vegetation/ExoVegetationSubsystem.h` | затопление травы/кустов (скрытие/возврат визуалов), глубина затопления корней деревьев |
| `AExoDebrisField` (пул Chaos-фрагментов, `EExoMaterial` плотности) | `Physics/ExoDebrisField.h` | плавучесть/сопротивление фрагментов, пробные объекты |
| `AExoPlayerCharacter` (CharacterMovement, камера, режимы Axe/Mining) | `Character/ExoPlayerCharacter.h` | плавание/ныряние/сопротивление воды |
| `AExoWorldEnvironment` (солнце, небо, туман, post-process) | `Rendering/ExoWorldEnvironment.h` | подводный post-process/дымка, туман у озёр |
| `UExoWindSubsystem` (`MPC_ExoWind`, `MPC_GlobalWind`) | `Vegetation/ExoWindSubsystem.h` | независим от воды; туман/вода не используют |
| `Content/FogArea/Blueprints/BP_FogArea` | пак пользователя | анимированный локальный туман над озёрами/водопадами |
| `Content/PebblesStonePack/Textures/T_Grass_4K_*` | пак пользователя | turf-слой земли (густота травы) |

**Как мир сообщает об изменении рельефа сейчас**: `UExoChunkSubsystem::ApplyDigOp` (локально/сервер) и `ApplyRemoteBatch` (клиент) применяют `FExoDigOp` к SDF-данным и вызывают `UVegetationSubsystem::OnTerrainEditedAuthoritative(Ops)`; загрузка чанка → `OnChunkReady`, выгрузка → `OnChunkUnloading`. **Единой шины событий рельефа нет** — для воды добавляются прямые вызовы `UExoWaterSubsystem::OnChunkReady/OnChunkUnloading/OnTerrainEdited` из `ExoChunkSubsystem` (минимальные правки).

## 3. Ограничения и выводы

1. **Rust Core отсутствует** → детерминированное ядро воды делаем на C++ в `Source/ExoWorld/Water/` (без FFI; пакетные вызовы не нужны). Вся симуляция не зависит от Unreal-рендера и размещена в отдельной подсистеме.
2. **Рельеф только вычитается** (копание углубляет/удаляет): насыпать «дамбу» существующим `FExoDigOp` нельзя. Вода получает **барьеры** (`AddBarrier/RemoveBarrier` — гидравлические препятствия-ячейки), которые в Stage 4 будет ставить строительство; для Stage 3 даётся отладочная команда `ExoWaterDam/ExoWaterUndam` (проверка сценария дамбы/перелива/восстановления потока). Смыкание с обвалами: collapse-операции — те же `FExoDigOp`.
3. **Бесконечный мир**: симулировать весь мир нельзя. Глобальный слой — детерминированная гидрология по Seed (тайлы 256 м, реки/ручьи/озёра/водопады, врезка русел в рельеф); локальный слой — разреженная 3D-сетка ячеек 1 м вокруг игрока + изменённых областей; за пределами активных областей — фиксированные граничные условия по базовой гидрологии с учётом притока/оттока в балансе массы.
4. **Растительность**: 240+ тыс. HISM-инстансов; затопление обрабатывается лениво (скрытие/возврат инстансов по изменённым чанкам, бюджет в тике), без пересборки генерации.
5. **Рендер**: вода — отдельный слой, независимый от симуляции; поверхность строится из состояния ячеек (без готовых полигонов), чанки 32 м; материал с преломлением/отражением/пеной; подводный пост-процесс и туман из `FogArea` — визуальные подсистемы.
6. **Сеть**: сервер авторитетен; события — компактные `FExoWaterEvent` (дельты ячеек/барьеров/уровней/связей), батчи ≤ ~1100 байт, отдельный `WaterSequence`; геометрия воды не передаётся; late join получает журнал/снимки состояния.
7. **Сохранение**: только дельты относительно базовой гидрологии (`w_x_y_z.exow`), манифест v5; чтение v1–v4 сохраняется.
8. **Производительность**: бюджет симуляции ~3 мс/тик на game thread (шаг 10 Гц, до 2 шагов/тик), спящие ячейки/регионы, лимит активных чанков (радиус 2 × 32 м), плоские массивы без аллокаций в шаге.

## 4. Архитектура будущей системы воды (ExoWorld Water Engine)

```
WorldSeed + FExoWorldGenerator (базовый рельеф)
        │
        ▼
ExoHydrology (чистая детерминированная функция Seed/позиция, тайлы 256 м)
  • высотная сетка → D8 сток → накопление → реки/ручьи
  • priority-flood → озёра/котловины
  • водопады, RegionId, FlowDir/Speed, SurfaceZ/BedZ
  • CarveSdfCm → врезка русел в SDF при генерации чанка
  • baseline water fills / wetness / CollectLakesInBox
        │                                  │
        ▼                                  ▼
UExoWaterSubsystem (ExoWaterSimulation)     AExoWaterWorldActor + M_ExoWater
  • разреженные 3D-ячейки 1 м, объём cm³      • меш поверхности из состояния ячеек
  • активные области вокруг игрока + правки   • UV0/UV1/UV2/VC: поток, глубина, пена
  • консервативный поток по 6 соседям         • водопады (вертикальные полотна), пена
  • граничные условия = baseline (резервуар)  • AExoWaterAtmosphere: BP_FogArea у озёр
  • журнал массы (in/out/error)               • подводный post-process (ExoWorldEnvironment)
  • журнал событий → Manager → сеть/диск
  • дельты по чанкам 32 м → ExoWorldPersistence v5 (w_*.exow)
        │                    │                    │
        ▼                    ▼                    ▼
ExoChunkSubsystem      ExoWaterPhysics       ExoVegetationSubsystem
 (OnTerrainEdited,      • buoyancy/drag       • затопление травы/кустов
  OnChunkReady,         • плавание/ныряние    • глубина у корней деревьев
  UV2 wetness в мешере) • Chaos-фрагменты
```

### Структуры данных и единицы
- Ячейка воды = куб **100 см**, выровнен по мировой метровой решётке (`FIntVector Cell` → мир `Cell*100`); объём ячейки 0..1 000 000 см³; скорость см/с; мировой Z вверх, LWC-координаты в см.
- `FExoWaterCell { VolumeCm3, Velocity, Flags }` — разреженная карта живых ячеек; `TMap<FIntVector,uint8> Barriers`; дельты `FExoWaterChunkDelta` (абсолютные объёмы изменённых ячеек + барьеры) по чанкам 32 м.
- `FExoHydroSample {Type, SurfaceZcm, BedZcm, FlowDir, FlowSpeedCmS, RegionId, DepthCm}` — базовая гидрология (река/ручей/озеро/водопад).
- События `FExoWaterEvent {Sequence, Type, Cell, CellB, VolumeCm3, Value, RegionId, RegionIdB, Cause, Flags}` (типы `WaterTerrainChanged, WaterFlowChanged, WaterVolumeChanged, WaterRegionConnected/Disconnected, WaterDamCreated/Destroyed, WaterLevelChanged, WaterCellsDelta, WaterBarrierDelta, WaterRegionReset`).

### Алгоритм симуляции (кратко; подробно — `WATER_SIMULATION.md`)
Гибрид: **глобальная квазистационарная гидрология** (детерминированная, без пошаговой симуляции) + **локальная разреженная 3D-ячеистая консервативная модель** (парные потоки между соседями по разности свободных напоров, гравитация на вертикальных рёбрах, ограничение переноса объёмом донора и ёмкостью приёмника, релаксация/подшаги, спящие области). Отказ от SPH/полной SWE обоснован: бесконечный мир, копание, пещеры/тоннели, тысячи одновременных взаимодействий, детерминизм и сохранение массы; визуальные волны/пена — GPU-материал, не симуляция.

### Изменения существующих подсистем (минимальные)
- `WorldGen/ExoWorldGenerator.cpp`: вызов `ExoHydrology::CarveSdfCm` в `GenerateChunk`; учёт воды в `FindSpawnPoint`.
- `World/ExoChunkSubsystem.*`: вызовы `UExoWaterSubsystem::OnChunkReady/OnChunkUnloading/OnTerrainEdited/OnTerrainEditedAuthoritative`.
- `Voxel/ExoMeshTypes.h`, `ExoChunkMesher.cpp`, `ExoChunkMeshComponent.cpp`: `UV2=(Wetness,Submersion)` из `ExoHydrology`.
- `World/ExoWorldManager.*`, `Character/ExoPlayerController.*`, `Character/ExoHUD.*`: водный журнал/сеть/RPC/консоль/HUD/отладка (по образцу Stage 2).
- `Persistence/ExoWorldPersistence.*`: v5 + `w_*.exow`.
- `Character/ExoPlayerCharacter.*`, `Physics/ExoDebrisField.*`: плавучесть/плавание.
- `Rendering/ExoWorldEnvironment.*`, `Scripts/import_assets.py`: подводный пост-процесс, мокрый шейдер, turf на PebblesStonePack.
- `Vegetation/ExoVegetationSubsystem.*`: затопление растений; `ExoWindSubsystem` + материалы: спокойная натуральная анимация только вблизи.
- Новое: `Source/ExoWorld/Water/*` (типы, гидрология, симуляция, рендерер, атмосфера, физика), `Networking/ExoWaterBatcher.*`, `Scripts/water/build_water_assets.py`, `Content/Water/*`.

## 5. План работ (субагенты Stage 3)

| Роль | Задача | Ключевые файлы |
|---|---|---|
| Архитектор/интегратор | контракты, ревью, сборка, QA, документация, упаковка .exe | `Water/ExoWaterTypes.h`, `ExoHydrology.h`, `ExoWaterSimulation.h`, README/ARCHITECTURE/ROADMAP |
| Agent A2 Water Simulation | `UExoWaterSubsystem`: ячейки, потоки, регионы, масса, дельты, события | `Water/ExoWaterSimulation.*`, `WATER_SIMULATION.md` |
| Agent A3 Rivers & Lakes | гидрология, врезка рек/озёр в SDF, baseline, спавн вне воды | `Water/ExoHydrology.*`, `WorldGen/ExoWorldGenerator.*`, `HYDROLOGY.md`, `RIVERS_AND_LAKES.md` |
| Agent A4 Rendering | `M_ExoWater` + текстуры, меш поверхности/водопады, подводный PP, туман `BP_FogArea` у озёр | `Water/ExoWaterRenderer.*`, `ExoWaterAtmosphere.*`, `Rendering/ExoWorldEnvironment.*`, `Scripts/water/build_water_assets.py`, `Content/Water/*`, `WATER_RENDERING.md` |
| Agent A5 Terrain Interaction | хуки чанков/копания, `UV2` wetness, документация | `Voxel/*`, `World/ExoChunkSubsystem.*`, `WATER_TERRAIN_INTERACTION.md` |
| Agent A6 Water Physics | плавучесть/сопротивление, Chaos-фрагменты, плавание/ныряние персонажа | `Water/ExoWaterPhysics.*`, `Physics/ExoDebrisField.*`, `Character/ExoPlayerCharacter.*`, `WATER_PHYSICS.md` |
| Agent A7 Persistence & Networking | v5 манифест + `w_*.exow`, батчер, журнал/сеть/RPC/консоль/HUD | `Persistence/*`, `Networking/ExoWaterBatcher.*`, `World/ExoWorldManager.*`, `Character/ExoPlayerController.*`, `Character/ExoHUD.*`, `WATER_PERSISTENCE.md`, `WATER_NETWORKING.md` |
| Agent K Wind/Materials | спокойная натуральная ветровая анимация (листья/ветки/трава), WPO только вблизи, Nanite WPO для лиственных, MPC_GlobalWind | `Scripts/vegetation/import_vegetation_assets.py`, `Content/Materials/Vegetation/*`, `Vegetation/ExoWindSubsystem.*`, `WIND_TUNING.md` |
| Agent G Terrain Material | turf на `PebblesStonePack T_Grass_4K`, мокрый шейдер по `UV2` | `Scripts/import_assets.py`, `Content/Materials/M_ExoMaster`, `MI_*`, `GROUND_AND_VOLUME.md` |
| Agent H Vegetation Density | снижение плотности/дальности травы, затопление травы/кустов/корней | `Vegetation/ExoVegetationGenerator.cpp`, `ExoVegetationSubsystem.*`, `VEGETATION_DENSITY.md` |
| Agent QA/Packaging (A8) | профилирование, сценарии, упаковка `.exe` | `Scripts/package.ps1`, `STAGE_3_PERFORMANCE.md`, тесты |

## 6. Риски

- Генерация гидрологии/врезка русел может затронуть детерминизм чанков и тесты Stage 1–2 (обязательна проверка `ExoSelfTest`).
- Стоимость `GenerateChunk` при врезке (кэш колонок + пропуск сухих чанков).
- Стабильность ячеистой модели (осцилляции) — подбор релаксации/порогов, спящие регионы, тесты.
- Нагрузка на GPU от полупрозрачной воды на большой площади + FogArea + подводный PP (бюджет 60+ FPS); Lumen/TSR настройки M из Stage 2.5 сохраняются.
- Упаковка `.exe` с 4K-контентом Frostscape/FogArea/PebblesStonePack (время cook, размер).
