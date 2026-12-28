# STAGE 2 AUDIT — состояние проекта перед этапом «Растительность»

Дата аудита: начало Stage 2. Проверены исходники, конфиги, собранные бинарники и документация Stage 1.

## 1. Фактическое состояние Stage 1

| Подсистема | Фактическое состояние | Где |
|---|---|---|
| Движок / язык | Unreal Engine 5.9, один runtime-модуль `ExoWorld` на C++20; Blueprints не используются | `ExoWorld.uproject`, `Source/ExoWorld` |
| **Rust Core** | **отсутствует полностью**: нет `Cargo.toml`, `.rs`, FFI-моста и Rust-библиотек. Архитектура Stage 1 — полностью C++ (Unreal). | — |
| Координаты | Unreal Z-up: X/Y горизонтально, Z вверх; единицы — сантиметры; `FVector` (double) для мира | `WorldGen`, `World/ExoChunkSubsystem` |
| Мир | 32×32×32 ячейки по 1 м (чанк 32 м), сетка сэмплов 35³ с ghost-слоем; высоты −9…+88 м | `Core/ExoWorldSettings.h` |
| Генерация | Детерминированный `FExoWorldGenerator` по seed; географические провинции, горные пояса, плато, долины, пещеры; поверхность/материал в `FExoChunkData` | `WorldGen/`, `Geology/` |
| Чанки / стриминг | `UExoChunkSubsystem`: фоновые `FAsyncTask` генерации и ремеша, очередь по приоритету, выгрузка, фоновый ремеш при смене LOD/кольца коллизии | `World/ExoChunkSubsystem.*` |
| SDF / мешинг | `int16` SDF (256/м) + `uint8` material; Surface Nets + QEF; секции по материалам; LOD 1/2/4/8 | `Voxel/` |
| LOD / коллизия | В профиле High (`ViewRadiusChunks=6`) рендер всего пузыря — LOD0; коллизия независима от LOD: кольцо 3×3 чанков (`CollisionRadiusChunks=1`); отложенный `RefreshAllChunkCollision` после старта физической сцены | `Core/ExoWorldSettings.h`, `World/ExoChunkSubsystem.cpp` |
| Геология | 10 материалов (+Air), встроенный реестр + опциональные `UExoMaterialDataAsset`; 7 руд: объёмные prospect-ячейки 24 м, формы Pod/Vein/Disseminated/CrystalGeode | `Geology/` |
| Копание | `FExoDigOp` (сфера/капсула/конус), 4 горных инструмента, Character ЛКМ, серверная валидация, синхронный ремеш + коллизия, пул Chaos-фрагментов | `Mining/`, `Physics/`, `Character/` |
| Устойчивость | `FExoStabilitySolver`: связность + пролёт свода, collapse-операции; подтверждён самотестом (43/43) | `Mining/ExoStabilitySolver.*` |
| Сохранение | `FExoWorldPersistence` v3: `world.exom` + `c_x_y_z.exod` (только изменённые чанки), атомарная запись; автосейв, F5, выход | `Persistence/` |
| Сеть | `AExoWorldManager` + `AExoPlayerController`: seed реплицируется, серверный журнал `FExoDigOp`, батчи по 22 операции ~20 Гц, RPC `Server_RequestDig`, `Server_RequestWorldSync`, `Client_ReceiveDeltaBatch`, `Client_ReceiveSyncInfo`, `FExoNetSyncTracker` | `World/`, `Networking/`, `Character/ExoPlayerController.*` |
| Персонаж | `AExoPlayerCharacter` (ACharacter, первый вид), `AExoPlayerController`, `AExoHUD`; заморозка до готовности чанков/коллизии | `Character/` |
| Рендер | `AExoWorldEnvironment`: солнце 60000 лк, SkyAtmosphere, SkyLight, экспоненциальный туман, PostProcess; Lumen GI/отражения и VSM в `DefaultEngine.ini`; 10 PBR-материалов `MI_<key>` (ambientCG CC0 2K) | `Rendering/`, `Content/` |
| Сборка | `ExoWorldEditor` и `ExoWorld` (Game) собираются; `ExoWorldServer` target не собирается бинарной поставкой UE 5.9; dedicated сервер проверен через `UnrealEditor.exe -server -nullrhi` | `Scripts/build.ps1`, `Scripts/run_server.ps1` |

### Проверенные ограничения Stage 1, важные для Stage 2

1. **LOD>0** (за пределами радиуса 6 чанков / Ultra) имеет экстраполированный ghost-слой и юбки — возможны щели; в Stage 2 деревья/трава не должны усугублять проблему (генерация растительности — на поверхности из `FExoChunkData`, привязана к чанкам).
2. **Фрагменты** — fallback-сфера; в Stage 2 появятся собственные ассеты древесных щепок/листвы.
3. **Сеть** — журнал один для `FExoDigOp`; для растительности нужен параллельный журнал компактных событий (без изменения формата террейна).
4. **Сохранение** — v3; для растительности добавляем отдельные файлы `v_x_y_z.exov` и версию манифеста 4 с обратной совместимостью чтения v3.
5. **Аудио** — отсутствует; в Stage 2 добавляются синтезированные WAV-ассеты (CC0/собственные) и пространственное воспроизведение.
6. **Инструмент** — ЛКМ в Stage 1 занята копанием. В Stage 2 добавляется режим топора (переключение `R`) без удаления горных инструментов и без параллельной системы ввода.

## 2. Решения по архитектуре Stage 2

- **Rust не добавляется.** Его нет в проекте; согласно заданию, при отсутствии Rust Core не создаём вторую конкурирующую архитектуру. Детерминированное ядро растительности реализуется на C++ в `Source/ExoWorld/Vegetation/` (pure data + генератор, пригодные для вызова из любого потока и потенциального будущего Rust-порта через плоский C ABI). Пакетная генерация на чанк — один вызов на чанк, без FFI на травинку.
- **Генерация растительности** выполняется в том же фоновом задании, что и генерация террейна чанка, после применения дельт к `FExoChunkData`. Она использует локальные SDF/материалы чанка для точной высоты/нормали поверхности и `FExoSurfaceSample` для биомов/климата. Один и тот же seed + координаты → одинаковые растения и ID.
- **Стабильные ID**: `uint64` = хеш от (`WorldSeed`, координаты чанка, тип, ячейка, вид, вариант); принадлежность чанку по ID и координате.
- **Визуал**:
  - Глобальный актор `AExoVegetationWorldActor` с HISM-компонентами по видам (детальный + упрощённый LOD) — без акторов на травинку/лист; добавление/удаление инстансов по чанкам.
  - Высокодетализированные модели: приоритетно CC0-модели Poly Haven (fir, pine, broadleaf, shrubs, grass, fern), импортированные в UE; если импорт/качество не подходят — процедурные glTF-модели (генератор Agent 2). Итоговый выбор фиксируется в `Content/Vegetation/render_manifest.json`.
  - Анимация ветра — Material WPO + `MPC_ExoWind`; маски: вершина/локальная высота (`LocalPosition`/vertex color), покачивание ствола ∝ высоте, флаттер листвы только на foliage-слотах; трава — по маске высоты травинки; реакция на игрока — через позицию игрока в MPC. Единый ветер `UExoWindSubsystem`.
- **Рубка**: топор — режим инструмента персонажа (R). Попадание определяется луч-капсула по детерминированному реестру стволов/кустов; клиент посылает намерение, сервер проверяет дистанцию/кулдаун/ID и применяет урон. Повреждённое дерево скрывается в HISM и заменяется актором `AExoTreeActor` с процедурной выемкой/светлой древесиной; при достижении нуля прочности — падение вокруг основания по детерминированной кривой с посадкой на текущий рельеф (сервер — авторитет; клиенты воспроизводят анимацию и получают финальную трансформацию). Поваленное дерево остаётся актором с коллизией; события `TreeDamageChanged`, `TreeFelled`, `TreeSettled`, `ShrubDestroyed` пишутся в дельты и сетевой журнал.
- **Взаимодействие с рельефом**: после серверного копания `UVegetationSubsystem::OnTerrainEditedServer` проверяет растения рядом с выемкой; потеря опоры → `Unstable` → при достаточной потере `TreeFelled(SupportLost)`; кусты при удалённом основании удаляются (`ShrubDestroyed`). Поваленные деревья при необходимости пересаживаются на новый рельеф.
- **Сеть**: отдельный журнал `FExoVegEvent` (`VegSequence`), батчи `FExoVegEventBatch` по существующей схеме; расширение `AExoWorldManager`/`AExoPlayerController` новыми RPC (`Server_RequestAxeHit`, `Server_RequestVegSync`, `Client_ReceiveVegEventBatch`, `Client_ReceiveVegSyncInfo`). Терrain-журнал и протокол Stage 1 не ломаются.
- **Сохранение**: `FExoWorldPersistence` расширяется `v_x_y_z.exov` и версией манифеста 4; события реплеятся поверх детерминированной генерации. Старые v3-сохранения читаются.

## 3. План работ и распределение (субагенты)

| Агент | Зона ответственности | Файлы |
|---|---|---|
| 1. Vegetation Architecture | Типы, ID, генератор размещения по чанкам/биомам, документация | `Vegetation/ExoVegetationTypes.h` (контракт), `ExoVegetationGenerator.*`, `ExoVegetationBiomes.*`, `VEGETATION_ARCHITECTURE.md` |
| 2. Trees & Procedural Models | Виды деревьев/кустов/трав, процедурный генератор glTF (fallback), `TREES.md` | `Vegetation/ExoVegetationSpecies.*`, `Scripts/vegetation/gen_vegetation_meshes.py`, `TREES.md` |
| 3. Wind & Animation | Единый ветер, MPC-параметры, `WIND_ANIMATION.md` | `Vegetation/ExoWindSubsystem.*`, `WIND_ANIMATION.md` |
| 4. Tree Cutting & Physics | Топор, повреждения, падение, поваленные деревья, взаимодействие с персонажем/HUD/PC | `Vegetation/ExoTreeActor.*`, `ExoVegetationEffects.*`, правки `Character/*`, `TREE_CUTTING.md` |
| 5. Grass & Shrubs | Глобальные HISM-компоненты, инстансинг, LOD/дистанции, трава/кусты, `GRASS_AND_SHRUBS.md` | `Vegetation/ExoVegetationWorldActor.*`, `ExoVegetationRenderLibrary.*` (совместно с 6), `GRASS_AND_SHRUBS.md` |
| 6. Rendering & Assets | CC0-ассеты (Poly Haven/ambientCG), импорт, материалы, MPC, manifest, звуки | `Scripts/vegetation/import_vegetation_assets.py`, `Content/Vegetation/*`, `SourceArt/Vegetation/*`, `STAGE_2_ASSET_SOURCES.md` |
| 7. Networking & Persistence | События/батчи, сохранение v4, `VEGETATION_PERSISTENCE.md`, `VEGETATION_NETWORKING.md` | `Networking/ExoVegEvents.h` (контракт), `ExoVegBatcher.*`, `Persistence/*` |
| 8. Integration & QA | После сборки ядра: тесты, профилирование, исправления, документация QA | `Tests/*`, `STAGE_2_PERFORMANCE.md` |
| Интегратор | Контракты, `UVegetationSubsystem`, интеграция с `UExoChunkSubsystem`, `AExoWorldManager`, сборка, отладка, итоговые проверки | `Vegetation/ExoVegetationSubsystem.*`, `World/*`, `README/ARCHITECTURE/ROADMAP` |

## 4. Критерии приёмки Stage 2 (фактические проверки)

1. Сборка `ExoWorldEditor` и `ExoWorld` без ошибок.
2. Самотест (обновлённый) + новые проверки: детерминизм растительности, уникальность ID, отсутствие растений на скалах/в воздухе, события рубки/падения, персистентность, батчинг.
3. Живой запуск: деревья/кустарники/трава видны, анимируются, рубка работает, дерево падает и остаётся в мире; сохранение/перезапуск восстанавливает состояние; dedicated server + клиент синхронизируют рубку и позднее подключение.
4. Профилирование: замер commit-времени генерации чанка с растительностью, FPS, количество HISM-инстансов/компонентов, физических тел.
5. Документация отражает фактическую реализацию и ограничения.
