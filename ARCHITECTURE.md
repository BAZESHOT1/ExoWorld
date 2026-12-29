# ExoWorld — Архитектура

> Этап 1: процедурный разрушаемый SDF-мир, геология и руды, копание, локальная физика, сохранение и сетевая основа.
>
> Этап 2: процедурная растительность (деревья, кустарники, трава), ветер (WPO), рубка топором, падение и поваленные деревья, потеря опоры после копания, сохранение v4 и сетевая синхронизация событий растительности. Детали — в [VEGETATION_ARCHITECTURE.md](VEGETATION_ARCHITECTURE.md), [TREES.md](TREES.md), [TREE_CUTTING.md](TREE_CUTTING.md), [WIND_ANIMATION.md](WIND_ANIMATION.md), [GRASS_AND_SHRUBS.md](GRASS_AND_SHRUBS.md), [VEGETATION_PERSISTENCE.md](VEGETATION_PERSISTENCE.md), [VEGETATION_NETWORKING.md](VEGETATION_NETWORKING.md), [STAGE_2_PERFORMANCE.md](STAGE_2_PERFORMANCE.md), [STAGE_2_ASSET_SOURCES.md](STAGE_2_ASSET_SOURCES.md).
>
> Этап 2.5 (визуальная и экологическая доводка): общая детерминированная маска зелени `ExoTurfField` (зелёный turf-слой земли + плотность травы/кустов), 4K-растительность Frostscape (Hemlock, папоротники, кусты, трава) как основной источник + процедурные лиственные с густыми кронами, объёмные материалы (parallax/cavity, two-sided foliage), заметные вырубки на стволе, плавное падение с посадкой в грунт. Детали — [GROUND_AND_VOLUME.md](GROUND_AND_VOLUME.md), [VEGETATION_DENSITY.md](VEGETATION_DENSITY.md), [STAGE_2_5_PLAN.md](STAGE_2_5_PLAN.md), [STAGE_2_ASSET_SOURCES.md](STAGE_2_ASSET_SOURCES.md).
>
> Этап 3 (ExoWorld Water Engine): детерминированная гидрология (реки/ручьи/озёра/водопады, врезка русел в SDF), локальная разреженная 3D-симуляция воды с сохранением массы и активными регионами, взаимодействие с копанием/тоннелями/барьерами (дамбами), реалистичный рендер воды (преломление, отражения, пена, водопады, подводный пост-процесс, туман `BP_FogArea` у озёр), плавучесть/плавание, сохранение v5 (`w_*.exow`) и сетевая синхронизация `FExoWaterEvent`. Детали — [STAGE_3_AUDIT.md](STAGE_3_AUDIT.md), [WATER_ARCHITECTURE.md](WATER_ARCHITECTURE.md), [WATER_SIMULATION.md](WATER_SIMULATION.md), [HYDROLOGY.md](HYDROLOGY.md), [RIVERS_AND_LAKES.md](RIVERS_AND_LAKES.md), [WATER_RENDERING.md](WATER_RENDERING.md), [WATER_TERRAIN_INTERACTION.md](WATER_TERRAIN_INTERACTION.md), [WATER_PHYSICS.md](WATER_PHYSICS.md), [WATER_PERSISTENCE.md](WATER_PERSISTENCE.md), [WATER_NETWORKING.md](WATER_NETWORKING.md), [STAGE_3_PERFORMANCE.md](STAGE_3_PERFORMANCE.md), [STAGE_3_ASSET_SOURCES.md](STAGE_3_ASSET_SOURCES.md).

## 1. Цели и принципы

- **Бесконечный детерминированный мир.** Форма, материалы и руды зависят только от `World Seed` и координат. Порядок загрузки чанков не влияет на результат.
- **Изменяемая геометрия — собственный runtime-конвейер.** SDF-сэмплы → Surface Nets (Dual Contouring class) → `UProceduralMeshComponent`. Nanite для воксельного мира не используется (он не поддерживает runtime-деформацию); Nanite оставлен для статичных high-poly объектов следующих этапов.
- **Один источник истины — сервер.** Клиент присылает намерение (`FExoDigOp`), сервер проверяет и применяет, клиенты получают компактные подтверждённые операции и перестраивают геометрию локально из того же Seed. Геометрия чанков по сети не передаётся.
- **Модульность.** Один runtime-модуль `ExoWorld`, внутри — логические каталоги с однонаправленными зависимостями. Критические системы на C++, Blueprints/Data Assets используются для параметров и расширения.

## 2. Структура кода

```
Source/ExoWorld/
  Core/          ExoTypes.h (enum'ы, FExoDigOp, ключи чанков), ExoWorldSettings, лог-категории
  WorldGen/      ExoNoise, ExoWorldGenerator — география, эрозионные прокси, пещеры, SDF; ExoTurfField.h (общая маска зелени/сухости/клочков)
  Geology/       ExoMaterialTypes, ExoMaterialDataAsset, ExoMaterialRegistry, ExoGeologyModel
  Voxel/         ExoVoxelData, ExoVoxelOps, ExoChunkMesher, ExoChunkMeshComponent
  World/         UExoChunkSubsystem (стриминг, LOD, правки, сохранение), AExoChunkActor, AExoWorldManager (сеть/авторитет)
  Mining/        ExoMiningTools (профили инструмента, валидация), ExoStabilitySolver (обвалы)
  Physics/       AExoDebrisField (пул Chaos-фрагментов)
  Character/     AExoPlayerCharacter (режимы Axe/Mining), AExoPlayerController (RPC копания и растительности), AExoHUD (debug view 8)
  Gameplay/      AExoGameMode (bootstrap, URL-параметры, спавн)
  Rendering/     AExoWorldEnvironment (Lumen-совместимое освещение, атмосфера, постобработка)
  Vegetation/    ExoVegetationTypes/Species/Generator (детерминированная генерация в фоновом чанк-джобе),
                 ExoVegetationSubsystem (рантайм-посредник), ExoVegetationWorldActor (HISM-визуалы),
                 ExoTreeActor (повреждённые/падающие/поваленные деревья), ExoWindSubsystem (ветер + MPC),
                 ExoVegetationRenderLibrary (render_manifest.json), ExoVegetationEffects (частицы/звук)
  Networking/    ExoNetTypes, ExoDeltaBatcher, ExoNetSyncTracker, ExoVegEvents, ExoVegBatcher, ExoVegSyncTracker, ExoWaterBatcher
  Persistence/   FExoWorldPersistence (v5: дельты чанков + события растительности + водные дельты w_*.exow)
  Water/         ExoWaterTypes, ExoHydrology (детерминированная гидрология + врезка русел),
                 ExoWaterSimulation (+ExoWaterSimCore) — UExoWaterSubsystem: разреженная 3D-симуляция,
                 ExoWaterRenderer (AExoWaterWorldActor: меш поверхности/водопадов из ячеек),
                 ExoWaterAtmosphere (туман BP_FogArea у озёр/водопадов), ExoWaterPhysics (плавучесть/сопротивление)
  Tests/         UExoSelfTestCommandlet (headless-проверки)
```

Зависимости направлены «сверху вниз»:

```
Character / Gameplay / Rendering
            │
        World (Subsystem, Manager) ─────── Vegetation (Subsystem, Generator, WorldActor, TreeActor, Wind)
       ┌────┼───────────────┬───────────────┐        │
   WorldGen  Mining       Physics       Persistence / Networking
       │      │                               (ExoVegBatcher, ExoVegEvents)
   Geology  Voxel ── Core (ExoTypes, Settings, Log) ◄── VegetationTypes
```

`Vegetation/ExoVegetationGenerator` не зависит от UObject-мира и вызывается из фонового воркера `FExoChunkBuildTask` (как и `FExoWorldGenerator`). `UVegetationSubsystem` — единственный рантайм-посредник между чанками, менеджером, персонажем и HUD; он не хранит собственных копий SDF, а спрашивает `UExoChunkSubsystem`.

`Core/ExoTypes.h` не зависит ни от чего, кроме `CoreMinimal`, поэтому его типы (`FExoDigOp`, `EExoMaterial`, `FExoChunkKey`) свободно используются всеми подсистемами, сохраняются и реплицируются.

## 3. Координаты, единицы и детерминизм

| Понятие | Значение |
|---|---|
| Мировые координаты | сантиметры (`FVector`, double precision / Large World Coordinates) |
| Ячейка SDF по умолчанию | 100 см (1 м), настраивается `ChunkCells` (кратно 8) и `VoxelSizeCm` |
| Чанк по умолчанию | 32×32×32 ячейки = 32 м; степень детализации 0..3 (шаг 1/2/4/8) |
| SDF | `int16`, 256 единиц на метр; **положительный = воздух, отрицательный = твердь** |
| Сетка сэмплов | `(Cells + 3)^3`: собственные углы чанка + 1 ghost-слой с каждой стороны |
| Индексация | sample `i` ↔ локальная координата `(i − 1) * VoxelSizeCm`; `i ∈ [1..Cells+1]` — углы чанка |
| Сид | `uint32`; все шумы и хэши выводятся из него; никакого общего мутабельного состояния |

Слой ghost-сэмплов — ключ к бесшовности: соседние чанки вычисляют граничную плоскость одной и той же глобальной функцией, а `FExoVoxelOps::ApplyDigOp` обновляет ghost-сэмплы соседей. Поэтому вершины Surface Nets на границе бит-в-бит совпадают у обоих чанков.

## 4. Поток данных

### 4.1 Генерация чанка

1. `AExoWorldManager::InitializeWorld` (сервер/standalone) или репликация seed (клиент) вызывают `UExoChunkSubsystem::InitializeWorld`.
2. `PrimeArea` синхронно строит ближайшие 3×3 колонки вокруг точки спавна, чтобы персонаж не провалился.
3. Далее `Tick` подсистемы раз в ~0.15 с пересчитывает `DesiredChunks` вокруг фокуса стриминга (камера/пешка), выгружает ненужные чанки и ставит в очередь:
   - **генерацию** отсутствующих чанков (LOD по расстоянию);
   - **remesh** загруженных чанков при смене LOD.
4. Задачи выполняются в фоне (`FAsyncTask` / пул потоков): `GenerateChunk` → применение операций из оверлея и с диска → `FExoChunkMesher::Build`. Game Thread только ставит задачи, забирает готовые результаты и применяет меши/коллизии (не более `MaxChunkBuildJobs` параллельно).
5. Результат применяется к `AExoChunkActor` → `UExoChunkMeshComponent::ApplyMesh`: по одной секции PMC на материал, коллизия готовится одним проходом.

Устаревшие результаты отбрасываются: у чанка есть `Serial`, который увеличивается при правках; задача, запущенная до правки или до смены LOD, не применяется. Для генерирующих задач дополнительно сравнивается число операций в снимке и в оверлее.

### 4.2 Копание

```
LMB (Character, локальный игрок)
  → trace по ECC_WorldStatic (только чанки), прогресс по твёрдости материала
  → FExoMiningTools::MakeDigOp
  → AExoPlayerController::RequestDig
       authority (standalone/listen host) → Manager::AuthoritativeApplyDig
       client → Server_RequestDig (Reliable, WithValidation)
  → Manager: валидация радиуса/длины/дистанции/рейт-лимита, выдача Sequence
  → Subsystem::ApplyDigOp: для всех задетых чанков (включая ghost-соседей)
        ApplyDigOp(Data) + запись в OverlayOps + пометка dirty
        синхронный remesh затронутых чанков (LOD0, коллизия)
  → Subsystem::EvaluateStability (connectivity + roof span)
        возможные collapse-операции с следующими Sequence, тем же путём
  → AExoDebrisField: детерминированные Chaos-фрагменты (пул)
  → Manager::Tick (20 Гц): рассылка FExoDeltaBatch через PC->Client_ReceiveDeltaBatch
  → клиент: PC дедуплицирует по Sequence → Manager::ApplyClientBatch
        → Subsystem::ApplyRemoteBatch (единичный remesh на чанк за батч) + косметические фрагменты
```

Клиент **не** меняет SDF до подтверждения сервера. Повторное применение операции идемпотентно (SDF только растёт в сторону воздуха).

### 4.3 Синхронизация после подключения

1. Клиент получает `ReplicatedSeed`, инициализирует локальный генератор и подсистему в режиме `bAuthoritative=false`.
2. `AExoPlayerController::Tick` после готовности мира вызывает `Server_RequestWorldSync(LastReceivedSequence)` и `Server_RequestVegSync(LastReceivedVegSequence)`.
3. Сервер находит в `OpLog` первый индекс с `Sequence > LastReceivedSequence`, ставит игрока в очередь и в темпе `MaxBatchesPerFlushPerPlayer` шлёт батчи через `Client_ReceiveDeltaBatch`; догнав хвост, отправляет `Client_ReceiveSyncInfo`.
4. Для растительности сервер параллельно ведёт отдельный журнал `VegEventLog` (`FExoVegEvent`, собственная монотонная `VegSequence`): находит первый индекс с `Sequence > LastReceivedVegSequence`, шлёт `FExoVegEventBatch` (≤ 12 событий, ≤ 1100 байт, `FExoVegBatcher`) через `Client_ReceiveVegEventBatch` и завершает `Client_ReceiveVegSyncInfo`. Журнал восстанавливается из `v_*.exov` после рестарта сервера.
5. Если клиент отстал/потерял состояние, он повторяет запрос; RPC Reliable + упорядоченность гарантируют доставку, а номера последовательностей защищают от повторов.

### 4.4 Растительность (Stage 2)

```
Фоновый чанк-джоб (FExoChunkBuildTask, после GenerateChunk + ApplyDigOp):
  → FExoVegetationGenerator::GenerateChunk(Coord, Terrain, WorldGen, Params, OutVeg)
      быстрый отсев по колонкам SDF → кэш климата на мировой решётке 4 м →
      биом (ClassifyBiome) → сетки 6 м (деревья) / 3 м (кусты) / 0.75 м (трава) →
      привязка к верхней поверхности SDF, уклон, материал, зазоры → FExo*Spawn с 64-битным ID
  → Game Thread: UVegetationSubsystem::OnChunkReady(Coord, Terrain, VegData)
      → AExoVegetationWorldActor::Add{Tree,Shrub,Grass}Visuals (HISM, detailed + low)
      → деревья с модификациями (damage/felled baseline) → AExoTreeActor

Рубка (Character, режим Axe, ЛКМ):
  → VTrace из камеры → FExoAxeTarget (дерево/куст) через UVegetationSubsystem::TraceAxeTarget
  → AExoPlayerController::RequestAxeHit
       authority → Manager::AuthoritativeAxeHit (рейт-лимит, дистанция, clamp урона)
       client    → Server_RequestAxeHit (Reliable, WithValidation) → Manager::AuthoritativeAxeHit
  → UVegetationSubsystem::AuthoritativeAxeHit: урон, выемка, стадия, событие Damage
  → при 0 HP: StartFellingServer → HISM-инстанс удаляется, AExoTreeActor::BeginFalling
       (кинематическое падение вокруг основания + детерминированное приземление на рельеф)
  → OnSettled → событие Settled с финальной трансформацией → AExoTreeActor::SnapFelled
  → Manager::SubmitVegetationEvents: VegSequence, VegEventLog, оверлей по чанкам, dirty set,
       рассылка батчей клиентам, сохранение v_*.exov

Копание (Manager::AuthoritativeApplyDig → Subsystem::ApplyDigOp):
  → UVegetationSubsystem::OnTerrainEditedAuthoritative(ops): проверка 9 точек опоры дерева
       (центр + 8 по радиусу 2.2×ствола) и 5 точек куста; ≤ 4 опор → Fell(SupportLost), ≤ 6 → Unstable

Ветер:
  UExoWindSubsystem (WorldSubsystem, тик 20 Гц) — детерминированная функция (Seed, Time):
  направление, сила, порывы → MPC_ExoWind (WindDir, WindStrength, Gust, WindTime, PlayerPos,
  PlayerPushRadius, PlayerPushStrength) → WPO материалов листвы/травы + приминание у игрока
```

## 5. Ключевые контракты

| Контракт | Где | Примечание |
|---|---|---|
| `FExoDigOp` | `Core/ExoTypes.h` | Единица правки мира: центр, ось, радиус, длина, профиль (Sphere/Capsule/Directional), seed, sequence, флаг обвала. Используется копанием, обвалами, сетью и сохранением. |
| `FExoChunkData` | `Voxel/ExoVoxelData.h` | Плотные SDF+material сэмплы. `SampleSdfCm`, `GetMaterialAtWorldCm`. |
| `FExoMeshBuffers` | `Voxel/ExoMeshTypes.h` | Секции по `EExoMaterial`; вершины/индексы/нормали/цвета/касательные. |
| `FExoMaterialDef` / `UExoMaterialDataAsset` | `Geology/` | Все свойства материала; встроенные значения + переопределение Data Asset'ами. |
| `FExoWorldPersistence` | `Persistence/` | `Open`, `LoadChunkOps`, `SaveChunkOps`, `Load/Save/Delete/ListSavedVegChunks`; манифест v4 (чтение v1–v3 сохранено), `c_x_y_z.exod` не изменился, события растительности — в `v_x_y_z.exov`. |
| `FExoDeltaBatch` | `Networking/ExoNetTypes.h` | Упаковка подтверждённых операций для RPC. |
| `FExoVegEvent` / `FExoVegEventBatch` | `Networking/ExoVegEvents.h` | Событие растительности (Id, ChunkCoord, Sequence, Type, Cause, Health, Hit*, FallYaw, финальная трансформация) и его батч; `FExoVegBatcher` режет журнал на ≤ 12 событий / ≤ 1100 байт. |
| `FExoSpeciesDef` | `Vegetation/ExoVegetationSpecies.h` | Таблица 13 видов: HP, прочность, варианты, высота/радиус, масштаб урона топором, sway/flutter, вес плотности. |
| `UVegetationSubsystem` | `Vegetation/ExoVegetationSubsystem.h` | Рантайм-посредник: загрузка/выгрузка чанков, HISM-визуалы, `AExoTreeActor`, применение событий (baseline/live/client), `AuthoritativeAxeHit`, `OnTerrainEditedAuthoritative`, `TraceAxeTarget`, `GetStats`. |
| `AExoVegetationWorldActor` | `Vegetation/ExoVegetationWorldActor.h` | Один актор на мир: HISM-компоненты по видам/вариантам/LOD, дистанции LOD, swap-remove handle-таблица. |
| `AExoTreeActor` | `Vegetation/ExoTreeActor.h` | Актор модифицированного дерева: `InitStanding`, `ApplyDamageVisual`, `BeginFalling`, `SnapFelled`, коллизия ствола/поваленного ствола. |
| `UExoWindSubsystem` | `Vegetation/ExoWindSubsystem.h` | Глобальный ветер (20 Гц), `MPC_ExoWind`, `ExoWind` console, `SetWindOverride/ClearWindOverride`. |
| `UExoChunkSubsystem` | `World/ExoChunkSubsystem.h` | Публичный фасад мира для персонажа, HUD, менеджера. |
| `AExoWorldManager` | `World/ExoWorldManager.h` | Авторитет, последовательности, журнал операций и журнал растительности, сеть, обвалы, сохранение. |

## 6. Настройки и профили качества

`UExoWorldSettings` (`Config=Game, DefaultConfig`, секция `[/Script/ExoWorld.ExoWorldSettings]` в `DefaultGame.ini`):

- `WorldSeed`, `ChunkCells`, `VoxelSizeCm`, `MinChunkY/MaxChunkY`;
- `ViewRadiusChunks`, `LOD0Radius..LOD2Radius`, `MaxChunkBuildJobs`, `MaxChunkApplyPerTick`, `SubSurfaceDepthMeters`;
- `InteractRangeCm`, `MaxActiveFragments`, `FragmentLifetimeSeconds`;
- `SaveSlot`, `bAutoLoadSave`, `bAutoSave`, `AutoSaveIntervalSeconds`;
- `Quality` (Low/Medium/High/Ultra; влияет на радиус обзора), `InstabilityRadiusCells`, `bEnableCollapses`.

URL-параметры: `?Seed=123&SaveSlot=MySlot&ResetSave=1`; командная строка: `-Seed=`, `-SaveSlot=`, `-ResetSave`.

## 7. Рендеринг

- Lumen GI/отражения, Virtual Shadow Maps, SkyAtmosphere, Directional Light + SkyLight (real-time capture), Exponential Height Fog (volumetric), Post Process — настраиваются в `DefaultEngine.ini` и `AExoWorldEnvironment`.
- Материалы мира — PBR-инстансы `MI_<material>` с трипланарной проекцией и вершинными данными (AO, вариация).
- Динамические меши — `UProceduralMeshComponent` (не Nanite). LOD>0 получают «юбки» (skirt) вдоль границ для маскировки T-стыков между уровнями.
- LOD0: полная детализация (в профиле High весь пузырь обзора радиусом 6 чанков); LOD1/2/3: облегчённые меши с юбками для больших радиусов.
- Коллизия отделена от рендер-LOD: complex-коллизия готовится для колец 3×3 чанков вокруг фокусного чанка (`CollisionRadiusChunks=1`); при пересечении границы чанка кольцо пересобирается в фоне. Чанки, построенные до старта физической сцены, перевариваются в первом тике `AExoWorldManager` (`RefreshAllChunkCollision`).
- **Растительность** рендерится одним `AExoVegetationWorldActor`: HISM-компоненты на (вид, вариант, LOD) — типично 36–45 компонентов, до ~64; один инстанс несёт detailed- и low-меш с дистанциями отсечения (деревья 95/220 м, кусты 55/140 м, трава 28/75 м; Low/Medium/Ultra — свои пресеты). Никаких акторов на травинку/лист; физических тел у HISM нет (NoCollision, `bDisableCollision`). Повреждённые/падающие/поваленные деревья — отдельные `AExoTreeActor` (≤ 1 на модифицированное дерево). Источники мешей (Stage 2.5): хвойные — Frostscape `SM_Hemlock_A..F`, кусты — `SM_Fern_*`/`SM_Bush_*`, трава — `SM_Grass_A/B` (Nanite/родные материалы Frostscape, 4K, Pivot Painter 2.0 ветер); лиственные (birch/oak/beech) — процедурные glTF `Generated/SM_Tree_*` с густыми кронами, LOD ~1586 тр. и нашими материалами `M_ExoTreeBark/M_ExoTreeFoliage`; произвольный масштаб меша задаётся полем `scale` в `Content/Vegetation/render_manifest.json`.
- **Земля и объём**: `ExoTurfField` (pure C++, детерминированная функция Seed/позиция/склон/материал) даёт `{Green, Dry, Clump}`. Мешер пишет `UV1 = (Green, Dry)` на поверхностные вершины (только Soil/Sand, с учётом склона/высоты); `M_ExoMaster` смешивает базовый PBR-слой с 4K-газоном Frostscape `T_GroundGrass_*` (BaseColor/Normal/ORM) по `UV1.x`, подмешивает сухую солому по `UV1.y`, добавляет world-space parallax по height-картам (`T_*_D`, до 7–9 см), cavity-затемнение/шероховатость и усиленный нормаль (27 сэмплов на пиксель). Тот же `Green` умножает плотность травы/кустов в генераторе: коричневый грунт (`Green→0`) почти без травы, зелёная земля (`Green→1`) — плотный покров.
- **Ветер**: `UExoWindSubsystem` (20 Гц) — детерминированная функция (Seed, Time) → `MPC_ExoWind` (наши материалы: `WindDir/WindStrength/Gust/WindTime/PlayerPos/PlayerPush*`) и, при наличии пака, `MPC_GlobalWind` Frostscape (`Wind Direction/Wind Strength/Wind Speed/Wind Noise/Wind Tiling`), `MPC_Season.WinterAmount=0`.

## 8. Сеть и сохранение

Подробности: [NETWORKING.md](NETWORKING.md), [VOXEL_ENGINE.md](VOXEL_ENGINE.md), [PHYSICS.md](PHYSICS.md), [GEOLOGY.md](GEOLOGY.md), [WORLD_GENERATION.md](WORLD_GENERATION.md), [ROADMAP.md](ROADMAP.md), [WATER_ARCHITECTURE.md](WATER_ARCHITECTURE.md), [WATER_PERSISTENCE.md](WATER_PERSISTENCE.md), [WATER_NETWORKING.md](WATER_NETWORKING.md).

- Dedicated Server target: `Source/ExoWorldServer.Target.cs`.
- `AExoWorldManager` реплицируется (`bAlwaysRelevant`), хранит seed, журналы операций рельефа (`OpLog`), событий растительности (`VegEventLog`) и воды (`WaterEventLog`) с независимыми последовательностями.
- Сохранение — только сервером: `Saved/WorldSaves/<slot>/world.exom` (манифест v5: счётчики чанков рельефа/растительности/воды) + `c_x_y_z.exod` (рельеф, формат v3) + `v_x_y_z.exov` (события растительности) + `w_x_y_z.exow` (водные дельты: изменённые ячейки и барьеры, записи по 20 байт); автосоздание при изменении, автосохранение по таймеру, запись при выходе. Клиенты в сети на диск не пишут. Менеджер передаёт в подсистему растительности только упорядоченные `FExoVegEvent`; восстановленный из `v_*.exov` журнал проигрывается как baseline (`ApplyBaselineVegEvent`) без анимаций. Водные дельты восстанавливаются в `UExoWaterSubsystem` (`RebuildDeltasFromPersistence`), журнал воды пересобирается из сохранённых дельт.
- **Вода (Stage 3)**: `UExoWaterSubsystem` — независимая от рендера подсистема мира: базовая гидрология `ExoHydrology` (тайлы 256 м, D8 flow accumulation + priority-flood, врезка русел через `CarveSdfCm` в `GenerateChunk`), разреженные 3D-ячейки 1 м (объём cm³), активные области вокруг фокуса (радиус 2 × 32 м) + правки, консервативный парный поток по 6 соседям (dead-band, релаксация, спящие регионы), граничные условия-резервуары по базовой гидрологии, журнал массы (initial + inflow − outflow − current). События `FExoWaterEvent` (дельты ячеек/барьеров, уровни, дамбы, регионы) → `FExoWaterBatcher` → RPC `Server_RequestWaterSync`, `Client_ReceiveWaterEventBatch`, `Client_ReceiveWaterSyncInfo`. `ExoChunkSubsystem` уведомляет воду о чанках и правках (`OnChunkReady/Unloading`, `OnTerrainEdited(Authoritative)`), мешер пишет `UV2=(Wetness, Submersion)`, `M_ExoMaster` затемняет/снижает шероховатость мокрых поверхностей. `AExoWaterWorldActor` строит поверхность/водопады из ячеек (PMC по чанкам), `AExoWaterAtmosphere` ставит `BP_FogArea` у озёр/водопадов, `ExoWorldEnvironment` делает подводный пост-процесс; `ExoWaterPhysics` — плавучесть/сопротивление, Chaos-фрагменты и плавание персонажа.

## 9. Расширяемость (этапы 3–4)

- **Вода (Stage 3)**: SDF-полости уже поддерживают произвольные формы; гидрология добавляется как отдельная полевая подсистема, читающая SDF-запросы и пишущая операции/события.
- **Ресурсы/инвентарь/строительство (Stage 4)**: материалы уже имеют `MiningTime`, `FragmentsPerDig`, `Density`, `ImpactSound`; `FExoDigOp` расширяем полями (Add/Replace) с повышением версии сохранения; инвентарь — надстройка над событиями добычи. Для растительности предусмотрены хуки `LogCreated` (брёвна при распиле) и `TreeDestroyed` (полное удаление) в `EVegEventType`/`ExoVegEvents.h`; распил брёвен и дроп ресурсов в Stage 2 не реализованы.
- **Новые материалы**: добавить `EExoMaterial` в конец enum, встроенное описание в `ExoMaterialRegistry.cpp`, при необходимости `UExoMaterialDataAsset` и PBR-инстанс `MI_<key>`.
- **Новые виды растений**: добавить значение в `EVegetationSpecies` до `Count`, строку в таблицу `ExoVegetationSpecies.cpp`, запись в `render_manifest.json` (или следовать соглашению об именах `SM_<Tree|Shrub|Grass>_<key>_<i>` / `_lod`) и веса в генератор.

## 10. Stage 3.1 — производительность, трава/рельеф, насыпь грунта, глубокие озёра, звук воды

- **Качество/производительность**: `UExoQualitySubsystem` (`Rendering/ExoQualitySubsystem.*`) применяет таблицы cvars Low/Medium/High/Ultra (Medium по умолчанию из `UExoWorldSettings::Quality`; `?Quality=` в `AExoGameMode`, живое переключение `Exo.Quality` / `ExoQuality`), синхронизирует воду (`Exo.Water.Quality/Mist/RenderRadius`), пишет лог кадров `ExoPerf:` (`ExoPerfLog` / `-ExoPerfLog`, CSV в `Saved/Profiling/`). Детали и замеры — `STAGE_3_1_PERFORMANCE.md`.
- **Растительность**: хвойные/папоротники/кусты Frostscape рендерятся нашими MI (`MI_Foliage_hemlock/fern/bush`, `MI_Bark_hemlock/bush` на `M_ExoTreeFoliage/Bark`, производные текстуры 2048²) и анимируются нашим ветром (`MPC_ExoWind`; родной PP2 выключен); дальняя трава — `M_ExoGrassFar` / `MI_Grass_*_far`; `FExoGrassSpawn` получил `SurfaceNormal/CellX/CellY`, `FExoVegetationGenerator::GenerateGrassCellsForChunk` + `UVegetationSubsystem::OnTerrainEdited/OnTerrainEditedAuthoritative` перегенерируют траву в зоне правки (бюджет 700 ячеек/тик; у клиентов — вызов из `ApplyRemoteBatch`).
- **Рельеф**: `EExoDigProfile::FillSphere=4 / FillCapsule=5` — аддитивная насыпь в `FExoVoxelOps::ApplyDigOp` (SDF = min(SDF, −shapeSDF), почва только новым сэмплам; формат `FExoDigOp`, чанков v3 и сети не менялся); `AExoWorldManager::AuthoritativeApplyFill`; клиентские шахтёрские RPC отклоняют профили >2; `ExoWaterDam` = 3 сферы насыпи, `ExoWaterUndam` = копание, `ExoRaise`, `ExoWaterWaterfall`, `ExoWaterBarrier/Unbarrier`.
- **Гидрология/симуляция**: двухпроходные тайлы для больших озёр (72×72 / 160×160, правило ≥24 ячеек глубже 9 м, bbox ≤60 ячеек, Safety-cap 80 м), водопады с перепадом ≥120 см при уклоне ≥0.15; `ExoWaterCore::ComputeColumnRange` — вертикальный диапазон водных колонок покрывает baseline-поверхность и дно (до 42 м, ≤64 слоёв, не зависит от фокуса), дормантные полные ячейки, вертикаль за сеткой — стена; provisional-активация сохраняет дельты.
- **Звук/давление**: `UExoWaterAudioSubsystem` (`Water/ExoWaterAudio.*`, 9 голосов, 10 CC0-WAV в `/Game/Audio/Water/`), `ExoWorldEnvironment` — визуальное давление на уши по глубине (`Pressure = saturate((SubmersionCm−70)/1200)`), `WATER_AUDIO.md`.

## 11. Stage 5 — инженерное строительство, энергосеть и промышленность

- **Модуль `Source/ExoWorld/Construction/`**: `ExoConstructionTypes.h` (контракт данных: `FExoBlockDef`, `FExoBlockInstance`, `FExoStructure`, `FExoConRequest/Event`), `ExoGridMath.*` (базис первой постройки, повороты, привязка, снап к структуре), `ExoStructure.cpp` + `ExoStructureOps.h` (решётка ячеек 25 см, занятость, слияние/разделение), `ExoConstructionSubsystem.*` (структуры, запросы Place/Upgrade/Remove/Toggle/SetBatteryMode/SetFilter/Queue/Cancel/Prioritize/MoveItem/SetAccess/Claim, 10-Гц тик симуляций, события `StructureSync`), `ExoStructureActor.*` (ISM-рендер по (меш, стадия)), `ExoBlockRegistry.*` (23 блока), `ExoPowerNetwork.*` (компоненты проводимости, солнце/АКБ/потребители, баланс), `ExoIndustryRegistry.*`/`ExoIndustry.*`/`ExoItemNetwork.*` (рецепты, очиститель/сборщик, порты/трубы/сети передачи), `ExoConstructionPersistence.*` (`structures.exost` JSON).
- **Интеграция**: `AExoPlayerController` — RPC `Server_ConRequest`, `Server_ConSyncRequest`, `Client_ReceiveConEvent`, команды `ExoConDemo/ExoConInfo/ExoConBuild/ExoConPanel`; `UExoBuildComponent` (призрак, привязка, киянка `TryMalletHit`, активация закреплённого на хотбаре блока); `ExoInteraction` (F: панель управления / киянка / еда); `UExoInventoryComponent` (хотбар: привязка предметов и закреплённые блоки `HotbarBlockIds`, авто-назначение только инструментов и еды, серверные слот-хелперы); `UExoProfileComponent` (еда); `UExoUISubsystem` (модалка панели управления, `HandleHotbarRightClick`); `SExoInventory` (drag&drop блоков/предметов на хотбар, «Съесть»), `SExoHud` (подсказки строительства, закреплённые блоки), `SExoControlPanel` (универсальная панель постройки). Документы: `STAGE_5_ARCHITECTURE.md`, `STAGE_5_AUDIT.md`, `STAGE_5_ASSET_SOURCES.md`.

## 12. Stage 5.1 / 5.2 — персонаж, инструменты из инвентаря, камни, компоненты/сборщики, панель базы, права/респавн, реки и туман, 3D-превью

- **Персонаж и вид от первого лица** (`Character/ExoCharacterVisuals.*`, `Character/ExoPlayerCharacter.*`): `UExoRemoteBodyComponent` (третье лицо, другим игрокам) на `SK_Survival_Character` (пак пользователя) с клипами `MM_Idle/Walk_InPlace/Run_Fwd/Jump/Fall_Loop/Land` (loop вручную, фаза шага переносится walk↔run), процедурный присед (component-space IK ног + опускание корпуса 30 см); `UExoFpArmComponent` (первое лицо, `OnlyOwnerSee`) — правая рука персонажа (upperarm_r-поддерево, остальные кости обнуляются в component-space), `ToolMesh` крепится к кисти (`HandWorld · GripOffset`), выбор предмета: блок в стройке → закреплённый блок → выбранный слот → пустая рука; для компонентов Stage 5.2 — `FExoItemDef::WorldMeshPath` (`/Game/Components/Meshes/SM_Comp_*`). QA cvars `Exo.Char.ShowRemoteBody/DebugThirdPerson/QAInfo/QAPinBlock/NoFpArm`. Документ `Docs/CHARACTER_VISUALS.md`.
- **Режимы инструмента от предмета в руке** (`ExoPlayerCharacter` gameplay): `EExoHeldMode { Hands, Axe, Mining, Mallet }`, `ResolveHeldModeForItem` каждый Tick по `UExoInventoryComponent::GetSelectedHotbarStack()`; топор — рубка 34 + копка рыхлых (×0.60), кирка/буры — копание всех пород по своему спеку, киянка — только удары/разбор, руки — рубка 10 + рыхлые ×0.55; `Q` — цикл по имеющимся инструментам (топор → лучший горный → киянка), `R` — топор ⇄ горный; `ExoTool` — QA-override. Киянка: `TryMalletHit` (только незавершённый блок, киянка в выбранной ячейке), `TryMalletDismantle` (любой прогресс → `RemoveBlock`), удержание ЛКМ — серия ударов (0.36 с), удержание ПКМ — серия разборов (0.40 с); возврат материалов в `RemoveBlockAuthoritative` (`1 ед. первого ингредиента + floor(R_i·h/4)`).
- **Камни** (`Rocks/ExoLooseRockSubsystem.*`, `ExoLooseRockWorldActor.*`): детерминированный рассев по 32-м чанкам (hash(seed, chunk, i)), проверка воды/уклона, 4 «стартовых» камня; HISM 5 вариантов; overlay-оболочка `M_RockHighlight`; `FindRockTarget/RequestPickRock`; RPC `Server_RequestPickRock/Server_RequestRockSync/Client_ReceiveRockPick/Client_ReceiveRockSyncDone`; `rocks.exost`. Документ `ROCKS.md`.
- **UI 5.1**: `ExoUIStyle` — 4 иконки буров (атлас 8×6, ячейки 44–47) + векторные fallback; `SExoMainMenu` — ползунок «Чувствительность мыши» (`MouseSensitivity` 0.2–3.0, чтение в `TurnInput/LookUpInput` с кэшем 0.5 с); `SExoHud` — `PaintProgressBar` (дерево HP% / блок Прогресс%), подпись `PickRock`; QA cvars `Exo.UI.QASliderDrag/QASettingsAction/QABar/QABarLabel`. Документ `Docs/STAGE_5_1_UI.md`.
- **Данные 5.2** (`Stage4/ExoItemRegistry.*`, `Construction/ExoBlockRegistry.*`, `ExoIndustryRegistry.*`, `ExoIndustry.cpp`, `ExoItemNetwork.cpp`, `ExoPowerNetwork.*`): 51 предмет / 13 рецептов игрока; 16 компонентов (10 обычных + 6 редких) с `WorldMeshPath`; 23 машинных рецепта (7 refiner + 10 `assembler` + 6 `assembler_advanced`); API `IsAdvancedRecipe/RecipeAllowedForBlock/RecipesForBlock`; 32 блока (23 + 9): `iron_sheathing, iron_frame, pipe_corner, pipe_t, pipe_x, pipe_corner_t, wind_turbine_small, assembler_advanced, base_panel`; прямая труба ±X; порты поворачиваются `LocalRot`; ветрогенератор: `PowerPeakW 450`, `WindCurve ((V−2.5)/8.5)^1.5` (0 при ≤2.5 / ≥28 м/с), `HeightFactor clamp(1+(HubZ−200)/2000·0.45, 0.55, 1.75)`, ×0.98; `FExoPowerEnv::WindSpeedMps` из `UExoWindSubsystem`.
- **Ротор** (`ExoStructureActor`): ISM на rotor-меш, `RotorTargetSpeedByBlock = RotorMaxRadPerSec·clamp(OutPowerW/(PeakW·0.98),0,1.15)` обновляется каждым `SyncFromStructure` (в т.ч. при совпадении visual hash), `Tick` сглаживает скорость (~1.5 с), интеграл угла, `UpdateInstanceTransform`; преобразование `Spin * (Offset * BlockXform)`.
- **База, права, респавн** (`Construction/ExoBaseSummary.*`, `ExoConstructionSubsystem.*`, `ExoConstructionPersistence.*`, `Stage4/ExoProfileComponent.*`, `ExoPlayerController.*`, `ExoPlayerCharacter.*`): запросы 14 `SetPlayerAccess` (C = маска изменяемых битов: 1 использование / 2 стройка ±50 м, D=1 добавить / 0 снять), 15 `SetRespawnPoint`, 16 `AdjustQueue` (B=-1 — авто-выбор сборщика; слияние в запись того же рецепта; ≤32 за раз, ≤64 всего), 17 `MoveItemBetween`, 18 `RequestPlayerList`; `StructureAllowsUse/StructureAllowsBuild`, `IsLocationProtectedFor` (AABB структуры + 5000 см; блокирует Place/Remove/Upgrade и `RequestDig` чужих зон); `ExoBase::GatherBase/ComputeRespawnLocation/BuildSpawnOptions/ApplySetPlayerAccess/ApplyAdjustQueue/ApplyMoveItemBetween/ComputeInvestedMaterials/GrantRemoveRefund`; RPC `Server_RequestPlayerList/Client_ReceivePlayerList`, `Server_RequestSpawnOptions/Client_ShowSpawnSelect`, `Server_RequestRespawn/Client_HideSpawnSelect/Client_OnRespawned`, `Client_NotifyProtectedDenied`; `ExoKill/ExoRespawn/ExoBaseInfo/ExoBaseSetRespawn/ExoBaseAccess/ExoBaseSelfTest/ExoBaseDismantle/ExoBaseUsePanel`; `structures.exost`: `respawn{enabled,x,y,z}`, `allowedUse[]`, `allowedBuild[]`. Документ `STAGE_5_2_BASE.md`.
- **UI 5.2** (`UI/SExoBasePanel.cpp`, `UI/SExoSpawnSelect.cpp`, `ExoUISubsystem.*`, `ExoUIStyle.*`, `SExoControlPanel.cpp`): модалки base panel (вкладки Обзор/Крафт компонентов/Инвентари/Доступ + сайдбар блоков на всех страницах) и spawn select; `IsGameplayInputBlocked` включает обе; `ExoUIStyle` — атлас 8×9 (+11 `comp_*`, 9 иконок блоков); `SExoControlPanel` — продвинутый сборщик (рецепты `RecipesForBlock`, очередь через `AdjustQueue`); QA-команды `ExoBasePanel/ExoBasePanelTab/ExoBaseQADemo`, cvars `Exo.UI.QABaseTab/QABaseSelectBlock/QASpawnSelect`, QAScript-операции `basepanel/basetab/baseselect/basespawnselect/spawnselect`. Документ `Docs/STAGE_5_2_UI.md`.
- **3D-превью блоков** (`UI/ExoBlockPreviewSubsystem.*`, `UI/SExoInventory.cpp`): `UExoBlockPreviewSubsystem` — скрытый preview-актёр (меш + 3 point-light + `USceneCaptureComponent2D`, `ShowOnlyActors`, только когда открыта вкладка «Строительство»), `GetMainPreviewTexture/SetMainBlock/SetMainSpin` (256², ~30 Гц), `GetBlockThumbnail(BlockId)` (кэш 128², ≤2 захвата/кадр), fallback на 2D-иконку/софт-куб без рендера. Документ `Docs/STAGE_5_2_BLOCK_PREVIEW.md`.
- **Реки и туман** (`Water/ExoHydrology.*`, `ExoWaterSimCore.h`, `ExoWaterSimulation.*`, `ExoWaterTypes.h`, `Water/ExoRiverSources.*`, `Water/ExoWaterAtmosphere.*`): сеть рек (истоки `SourceId/PowerM3s = clamp(0.002·Acc, 0.05, 25)`, `RegionId` по озеру/выходу, `CollectRiversInBox`, `CollectRiverSourcesInBox`, `GetRiverCellInfo`); `ExoRiverSources` — базовые источники + `ExoRiverSourceAdd/Remove/Restore/List/Info`, `rivers.exost`; сим: `SourceInflow` (постоянный напор +10 см, boost при подпоре), bank confinement (`BankFreeboardCm 25` + `BankOverflowHeadCm 30`) из канальных ячеек в не-канальные, `SourceInflowCm3` в ledger; туман: `AExoWaterAtmosphere` + `M_MistSoft` (Unlit/Translucent/TwoSided/DepthFade 140) + `SM_MistPuff` + `AExoWaterMistPuff` (3 компонента), `Exo.Water.MistMode 0/1/2`, цели озёра/реки/водопады (до 12). Документы `STAGE_5_2_RIVERS.md`, `STAGE_5_2_FOG.md`.

## 13. Stage 5.3 — герметичность воды, сеть источников рек, серый туман, хват/анимации, категории, сид

- **Вода и постройки** (`Water/ExoWaterSimCore.h`, `ExoWaterSimulation.*`, `ExoWaterTypes.h`; вызовы из `Construction/ExoConstructionSubsystem.*`): `IWaterHost::QueryConstructionMask(X,Y,Z)` (64-битная маска 4×4×4 под-вокселей 25 см на ячейку 1 м), `CF_ConSolid` при ≥32/64; грань проходима только при открытом квадрате 2×2 (0.5×0.5 м) в 4×4 под-квадратах, расход × open/16; `UExoWaterSubsystem::NotifyConstructionChanged(FBox)` (бокс +2 м, пересчёт масок/ячеек, вытеснение воды с записью в ledger, пробуждение колонок и рендера), `RebuildConstructionMasks()`, `GetConstructionStats(MaskCells, SolidCells, Serial)`; Construction вызывает `NotifyWaterConstructionChanged` после Place/Upgrade/Remove/Merge/Split/Load/Install и `StructureSync` на клиентах; `ExoWaterConstructionStats`, `ExoBaseInfo` печатает статистику. Документы `STAGE_5_3_WATERTIGHT.md`, `STAGE_5_3_WATERTIGHT_HOOKS.md`.
- **Сеть источников рек** (`Water/ExoRiverSources.*`, `ExoWaterSimulation.*`, `Character/ExoPlayerController.*`): `ExportSnapshot/ImportSnapshot` (JSON kind ExoRiverSources v1: seed, rev, nextCustomId, suppressed[], custom[]), `ApplyClientSnapshot` (guard'ы: kind/version/seed/rev; идемпотентность; зеркало baseline и feed), RPC `Server_RequestRiverSourceSync` → `Client_ReceiveRiverSources`, `BroadcastSnapshot` при мутациях/инициализации (rev++), клиентский цикл `UpdateRiverSourceSync` (запрос после `IsWaterSyncComplete`, 1.5 с до успеха, затем keepalive 4 с); `ExoRiverNetStatus`. Документ `STAGE_5_3_RIVER_NET.md`.
- **Туман** (`Water/ExoWaterAtmosphere.*`, `M_MistSoft`): по умолчанию только озёра (`MaxMistActors=8`, `MaxLakePuffs=8`), `Exo.Water.MistRivers/MistFalls` (0 по умолчанию); материал: `Emissive = max(Color*Brightness*(...)*(...), MinEmissive=1.25)`, `Opacity = min(..., MaxOpacity=0.40)`; `MistColor=(0.79,0.81,0.83)`, `MistBrightness=2.0`; `MistMode 0/1/2` сохранены. Документ `STAGE_5_3_FOG.md`.
- **Деревья** (`Trees/ExoTreeTypes.h`, `ExoTreeMath.cpp`, `ExoAlderActor.*`): `StandingRotation(Yaw)`, `StandingTiltedRotation(Yaw, LocalAxis, AngleRad) = Q_yaw·Q_tilt`, `StandingShakeAxisLocal(Yaw, HitYaw)`; встряска `ApplyStandingPose(StandingTiltedRotation(...))` → `RestoreStandingPose()`; удалены `Root->SetRelativeRotation(Zero)` из `InitStanding/BeginFalling/SnapFelled/FinishFall` (падение не тронуто). Документ `STAGE_5_3_TREEFIX.md`.
- **Характер/анимации** (`Character/ExoCharacterVisuals.*`): `UExoFpArmComponent` — детерминированная пересборка позы руки от референса с позингом 23 костей пальцев (thumb_01–03_r, metacarpal/01/02/03_r), пальмовая система координат (X кисть→костяшки, Z нормаль ладони), `FExoFpHandPose` (Grip: сгибы 46–70°, thumb oppose 30°, рукоять через кулак; Palm: открытая ладонь вверх, блок +2.5 см над ладонью; SmallItem; Empty), крепление предмета `GripInPalm·PalmFrameCS·ArmWorld`; ключевые позы замаха `SampleActiveSwing` (Catmull-Rom, сглаживание 26/с, поворот вокруг `FpShoulderCam`): топор/кирка-в-режиме-топора 0.52 с (impact 0.4615 = `AxeHitTime/AxeSwingDuration`), кирка-копание: заряд + `PickStrikeTimer` 0.42 с (impact 0.215 при `MiningProgress ≥ 0.92`), киянка, буры; QA `Exo.Char.QAPose`, `qapose`, `mine`, `mode`, `aim`. Документ `Docs/CHARACTER_VISUALS.md` §Stage 5.3.
- **Категории** (`Construction/ExoConstructionTypes.h` `EExoBlockCategory {Construction=0, Storage=1, Production=2, Energy=3, Control=4}`, `ExoBlockRegistry.cpp`, `UI/SExoInventory.cpp`): 18/6/3/4/1, подписи `CategoryLabel`, чипы «Все» + 5 категорий, 3D-миниатюры без изменений. Документ `Docs/STAGE_5_3_UI.md`.
- **Сид новой игры** (`UI/SExoMainMenu.cpp`, `UI/ExoUISubsystem.*`): карточка «Новый мир» с полем «Сид мира» (цифры, uint32), «Случайный», `StartNewWorld(uint32 Seed)` → `Seed=%u&SaveSlot=…&ResetSave=1&SkipMenu=1&Quality=…`; Enter в поле фиксирует, Enter/«Создать мир» запускает; сид общий с сетевой страницей. Документ `Docs/STAGE_5_3_UI.md`.

## 14. Stage 5.4 — безопасные реки, магнитная сборка, кресло пилота, динамические структуры

- **Гидрология** (`Water/ExoHydrology.cpp`, `STAGE_5_4_RIVERS.md`): пост-обработка ячеек потока в тайле — `SCeil` (минимум рельефа в ±2 гидро-ячейки с под-семплингом минус `BankClearanceCm 100` + `CarveBleedMarginCm 25`), поглощение «рукавов» озером (фиксированная точка), `S(c) = clamp(0.65·Smax + 0.35·DownS, FloorS, Smax)` с `FloorS = S(receiver)+0.25` (или уровень озера), `MinSourceDropCm 1200`, валидация истоков (верхние 70% водосбора ±16 ячеек, рельеф выше ≥ 300 см, не озеро/не рядом), `SourceBasinMinFrac 0.30`, демоушен невалидных истоков. Новые константы/функции в `ExoHydrologyInternal.h`; 18 проверок (`HydrologyGenerationSelfTests`).
- **Магнитная сборка** (`Construction/ExoGridMath.h/.cpp`, `Stage4/ExoBuildComponent.*`, `STAGE_5_4_BUILDING.md`): `ExoGrid::FindMagneticBlockPick` (ray vs cell-боксы всех структур, near-miss 30 см), `ExoGrid::SnapMagneticFace` (6 граней в локальных осях, скоринг по нормали/лучу, cap-preference 14 см, Center/Edge/Corner, поворот footprint), `ProjectionDistanceCm` 150–3000 (шаг 50, дефолт 600), `GetProjectionDistanceCm/SetProjectionDistanceCm/AdjustProjectionDistance/IsAirProjectionActive`, `SnapKindAir = 20`; поверхность при pitch ≤ −10°, иначе воздух на `camera + viewDir × dist` со снапом к сетке; Ctrl+колесо: `AExoPlayerController::HandleUIHotbarPrev/Next` (±1 нота: вверх — дальше, вниз — ближе) и `UExoUISubsystem::OnMouseWheel`; QA `ExoBuildDist/ExoBuildSnapInfo/ExoBuildPlace`.
- **Динамика/плавучесть** (`Construction/ExoBaseSummary.*` (`ExoDyn`), `ExoConstructionSubsystem.*`, `ExoStructureActor.*`, `ExoConstructionPersistence.cpp`, `STAGE_5_4_DYNAMICS.md`): `ExoDyn::IsStructureGrounded` (нижняя грань vs рельеф, допуск 12 см; неизвестный рельеф → статическая), `TickDynamics` в `SimTick` (10 Гц, 2 подшага), константы ρ=1000, g=9.81, Cd=1.1, демпфирование 1.2/0.15 и 4.0/0.8, `MaxTiltDeg 30`, `MaxAngularVelocity 75°/с`, метацентрическая жёсткость 22/с², сон (1 см/с, 0.4°/с, 3 Н); `MassKg`/`BuoyancyVolumeCm3` из `Def` (33 блока, явные значения в `ExoBlockRegistry.cpp`); `StructureMotionSync` (тип 12), `AExoStructureActor::SetMotionTarget/SnapActorToTransform` (интерполяция 12/с); JSON-поля динамики в `structures.exost`.
- **Кресло пилота** (`ExoBlockRegistry.cpp` блок `pilot_seat`/`SM_Con_pilot_seat`, `ExoInteraction::SitSeat`, `HandleSitSeat`, `AExoPlayerController::RequestSitSeat/IsSeated/GetSeatedStructureId/GetSeatedBlockIndex/Client_OnPilotSeatChanged`, `AExoPlayerCharacter::SetSeatedState`, `UI/ExoUISubsystem::{OpenPilotPanel,ClosePilotPanel,IsPilotPanelOpen,…}`, `SExoBasePanel` pilot mode, `SExoHud` seated hint, `ExoUIStyle` `block_pilot_seat`): посадка ≤ 500 см, `CanUse`, одно место — один игрок; телепорт с приседом (камера в кресле), ввод заблокирован; вставание F/Esc; авто-вставание при сносе/смерти/респавне. QA: `ExoDynInfo/ExoDynTest/ExoPilotTest/ExoSitSeat/ExoStandUp/ExoPilotPanel/ExoPilotDynDemo/Exo.UI.QAPilot`. Документ `Docs/STAGE_5_4_UI.md`.
