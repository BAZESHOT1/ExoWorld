# Stage 5.9 WATER-SIM — скорость обработки воды + физика потоков, скатов, водопадов, волн и течений

Агент **WATER-SIM** (параллельно с WATER-VIS — визуал/материалы/эффекты; VEH-CORE — машины/персонаж).
Все существующие публичные сигнатуры сохранены (`GetColumnSurface(float XCm, float YCm, float& OutSurfaceZcm, uint8& OutBodyType, float& OutSpeedCmS)` и др.), изменения только аддитивные. Все новые поля производные (derived), в сохранения/дельты/события не пишутся — формат w_*.exow / water delta / RPC не менялся.

## 1. Изменённые / добавленные файлы

| Файл | Что сделано |
|---|---|
| `Source/ExoWorld/Water/ExoWaterSimCore.h` | Stage 5.9: оптимизации `Step()` (in-place merge/prune, O(1) `WakeColumn`, кэш соседей колонок, кэш последнего dirty-chunk, вектор событий с флагом `CF_EventPending`, early-out в `ProcessEdge`, `TopWaterLayer` hint, кэш колонки источника); физика: энергетический уклон/скаты, сужения, тонкие плёнки, `Aeration`/`ImpactSpeed`/`CF_Rapids`, всплеск аэрации в plunge-pool, `StatsEpoch`; исключение «сухого воздуха над частичной водой» из fluent-фронта. |
| `Source/ExoWorld/Water/ExoWaterWaves.h` (новый, pure C++) | Аналитическая модель волн: энергия ветра (attack/release), 3 направленные синусоиды с глубоководной дисперсией, затухание у берега по глубине, кольца-ряби от ударов (expand + exp decay), жёсткие границы height/slope. |
| `Source/ExoWorld/Water/ExoWaterTypes.h` | Аддитивные поля: `FExoWaterCellView::Aeration01/ImpactSpeedCmS/bRapids/WaveEnergy01`; `FExoWaterQueryResult::Aeration01/ImpactSpeedCmS/bRapids`; новые `FExoWaterFlowSample`, `FExoWaterWaveSample`; телеметрия в `FExoWaterStats` (FluentCells, PendingFluentCells, PendingColumns, SimStepsTotal, PeakSimMs, AvgStepMs, LastActivationMs/RiverTickMs/EventFlushMs/RegionMs, EventsEmitted, DirtyRenderChunks, WaveEnergy01, ActiveRipples). |
| `Source/ExoWorld/Water/ExoWaterSimulation.h/.cpp` | Новые API `GetFlowAt`, `GetSurfaceWaveAt`, `AddWaterRipple`, `GetWaveEnergy01`; cvars `Exo.Water.Waves`, `Exo.Water.WaveWindSpeed`, `Exo.Water.WaveHeightCm`, `Exo.Water.WaveRippleCm`, `Exo.Water.StatsInterval`; команда `Exo.Water.Stats`; инструментация Tick по фазам; троттлинг кэша `GetStats()`; волны/рябь; `ExoWaterSim::SelfTests` (все Stage 5.9 проверки). |
| `Source/ExoWorld/Water/ExoWaterPhysics.h/.cpp` | Новый чистый helper `ComputeCurrentPushForce` (снос течением + подъём от аэрации/турбулентности по `FExoWaterFlowSample`, ограничение ускорения 2000 cm/s²) для VEH-CORE/динамических структур. `UExoWaterBuoyancyComponent` и `ComputeBuoyancyAndDrag` не менялись (уже используют `Water.Velocity` для относительного drag → течение тянет плавающие тела автоматически). |
| `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` | Минимальная врезка: `#include "Water/ExoWaterSimulation.h"` + блок вызова `ExoWaterSim::SelfTests` после Stage 5.2 rivers. |
| `Tools/WaterHarness/WaterHarness.cpp` | Обновлены 2 ожидания размера fluent-множества (2048→1024 для глубокого озера, 18432→9216 для 9 колонок) — следствие намеренного исключения «сухого воздуха над поверхностью» из фронта; все физические проверки (уровни, шаги сна, массы) прошли без изменений. |

Не трогал: `ExoWaterRenderer.*`, `ExoWaterAtmosphere.*`, `Scripts/water/*`, `Content/Water/*`, `ExoWaterAudio.*`, `ExoHydrology.*`, `ExoRiverSources.*`.

## 2. Часть 1 — производительность: где уходило время (baseline, offline-бенчмарк ядра)

Бенчмарк `Tools/WaterHarness`-совместимого ядра (MSVC `/O2`, синтетический хост, 5×5 колонок = 25 чанков):

| Сценарий | Fluent (до) | Время/шаг (до) |
|---|---|---|
| S1 озеро 25 колонок, 12 слоёв воды, до засыпания (6 шагов) | 51 200 | 27 ms/шаг (163 ms всего) |
| S1b озеро + возмущение, 200 шагов (75 бодрствующих) | 51 501 | 13.2 ms/шаг в среднем (2631 ms) |
| S2 река 16 м шириной, уклон 3 см/м, 500 шагов | 29 218 | 8.0 ms/шаг (4020 ms) |
| S3 плоский бассейн 5×5 после InjectWater, 300 шагов | 8 480 | 1.03 ms/шаг (310 ms) |
| S3b тот же, до засыпания (776 шагов) | 14 222 | 2.73 ms/шаг (2120 ms) |

Профилирование по секциям `Step()` (суммарно за прогон): sweep 11.4 s, velocity/after-step 8.0 s, prune 7.5 s, reset 2.5 s, sources+pending 0.35 s, sleep 0.04 s.

Причины:
- **Fluent-фронт раздут в 2 раза**: `MarkWaterCell` добавлял в fluent сухую воздушную клетку прямо НАД каждой частичной водной клеткой. Такая клетка никогда не может получить воду по вертикали (её head = потолок донора ≥ head воды), но каждый шаг участвовала в reset/sweep/prune.
- **`PruneFluent` / `ApplyPendingFluent`** каждый шаг аллоцировали и копировали весь вектор fluent (51 тыс. записей) и вызывали `HasWaterNeighbourOrReservoir` (6 поисков соседей) для всех воздушных клеток.
- **`WakeColumn` / `SleepColumn`** сканировали всю сетку колонки (1024×слои ≈ 25 тыс. клеток) при каждом пробуждении/засыпании; `WakeColumn` вызывался из `ProcessEdge` при каждом касании спящей колонки.
- **`AfterStepCellChanged`** на каждую изменившуюся клетку каждого шага делал вставку в `unordered_set<FCellKey> PendingEventCells` + `unordered_set<FChunkKey>` для рендера/дельт (4 хеш-операции на клетку).
- **`InjectSources`** каждый шаг искал колонку источника в `ColumnMap` и сканировал колонку сверху до воды.
- **`GetStats()` (HUD каждый кадр)** при любом `MutationCounter` (т.е. каждый тик, пока река течёт) пересчитывал `ComputeCounts` по всем активным клеткам (300–460 тыс.) и собирал `TSet` по всем дельтам/барьерам.
- **Колонки-соседи** искались в `ColumnMap` 4×на колонку каждый шаг.

### Что оптимизировано (числа после)

| Оптимизация | Эффект |
|---|---|
| Исключён сухой воздух над частичной водой из fluent-фронта (`MarkWaterCell`, только `+Z` при `Volume==0`) | Fluent озера 51 200 → 28 700; 9 колонок 18 432 → 10 332. Подъём/спад воды по-прежнему распространяется горизонтальной разметкой и через `-Z` (падение), физика идентична (harness: все уровни/шаги/массы совпали). |
| `PruneFluent` — in-place компакция; `ApplyPendingFluent` — append + `std::inplace_merge` + unique (без аллокаций) | Убраны O(F) аллокации/копии каждый шаг. |
| `WakeColumn` O(1) (без сканирования 25 тыс. клеток); `SleepColumn` без изменений | Убрано основное bookkeeping-эхо при затухании озера. |
| `ProcessEdge`: fast-path `A.Volume<=0 && B.Volume<=0` и «обе полные» | Отсекает большую часть рёбер воздух-воздух/полный-полный без чтения колонок/head. |
| `PendingEventCells`: `std::vector` + флаг `CF_EventPending` (без `unordered_set`), `ClearPendingEvents()` | Нет хеш-вставок на клетку каждый шаг. |
| Кэш последнего chunk-key в `MarkRenderChunk` / `MarkDeltaChunk` | Повторные вставки в том же чанке — сравнение 3 int. |
| Кэш соседей колонок `FColumn::NbrCol[4]` (`RelinkColumnNeighbours` при активации/деактивации) | Нет 100 `ColumnMap.find` на шаг. |
| `FSource::CachedCol` + `FColumn::TopWaterLayer` (подсказка сканирования) | Убран hash-lookup источника на шаг; скан колонки источника начинается с верхнего водного слоя. |
| `RefreshCachedCounts`: `Sim.StatsEpoch` (не-Step мутаторы) + троттлинг 0.25 с для Step-изменений | HUD `GetStats()` больше не сканирует 300–460 тыс. клеток каждый кадр; тесты после `ForceSimulateSteps`/правок видят свежие счётчики сразу (`MarkStatsDirty`). |
| `IsIdle()` один раз на тик (и только если есть шанс на 2-й шаг) | Убран per-step проход по колонкам+источникам. |
| `Step()`: `bStill` fast-path (нет flux/скорости/аэрации/изменений) + предвычисленный `exp(-dt/Tau)` | Спокойные клетки пропускают расчёт скорости/сглаживания/аэрации. |
| `ClearDirtyRenderChunks/ClearDirtyDeltaChunks` | Сброс кэша последнего chunk-key вместе с очередью. |

**После (тот же бенчмарк, та же машина, с учётом фоновой нагрузки других агентов ~±15%):**

| Сценарий | Fluent (после) | Время (после) | Ускорение |
|---|---|---|---|
| S1 озеро до сна | 28 700 (peak) | 143–179 ms / 6 шагов | ~1.0–1.15× |
| S1b озеро + возмущение, 200 шагов | 29 324 | 1274 ms (6.4 ms/шаг по 200 шагам) | **~1.6–2.1×** |
| S2 река 500 шагов | 17 394 | 3209 ms | ~1.25× |
| S2b река steady | 22 704 | 6462 ms | ~1.07× |
| S3 плоский бассейн 300 шагов | 4 705 | 235 ms (0.78 ms/шаг) | ~1.3× |
| S3b бассейн до сна | 7 600 | 3090 ms | шумно (0.9–1.05×) |
| Harness Test 10 (9 колонок, 40 м озеро, 400 шагов) | 9 216 (было 18 432) | **0.26–0.29 ms/шаг (было 3.02 ms/шаг)** | **~10×** |
| Harness Performance (9 колонок, бассейн 9 216 клеток) | 9 216 (было 18 432) | 0.69–0.77 ms/шаг (было 2.46 ms/шаг) | ~3.2× |
| Harness Test 7 глубокое озеро (1 колонка), до сна | 1 024 (было 2 048) | 0.13 ms/шаг (было 0.28) | ~2× |

Не сделано (осознанно, чтобы не менять порядок Gauss-Seidel и не ломать калибровки/тесты): переписывание sweep на SoA/плоские индексы, «активные пятна» вместо полного fluent-свипа, замена `DeltaVolumes` на открытую адресацию. Это следующие кандидаты, если профиль в игре покажет >1 мс на шаг.

## 3. Часть 2 — физика: формулы, константы, поля

### 3.1 Потоки на уклонах / скаты (rapids, cascades) — `ExoWaterSimCore.h`, `Step()` шаг 3
Массовый закон (beta·A·|dh|, консервативный, детерминированный порядок рёбер) **не изменён** — калибровки, засыпание, устойчивость и все старые тесты сохранены. Кинематическая скорость потока усилена энергетическим уклоном:
- Для каждой водной клетки ищется максимальный перепад `dh_down = H(cell) − H(neighbour)` по 4 горизонтальным соседям (для сухой клетки приёмник — её дно, т.е. свободный перепад через уступ).
- `v_slope = SlopeSpeedFactor · sqrt(2·g·dh_down) · Gain`, `g = 980 cm/s²`, `SlopeSpeedFactor = 0.42`, `SlopeMinDropCm = 0.15`.
- `Gain = 1 + ConstrictionBoost·min(1, 0.5·(Walls−1))` при `Walls ≥ 2` (сужение: соседние клетки-стены/барьеры/берег), `ConstrictionBoost = 0.35`; плюс `SheetRunoffBoost·(1 − 2·fill)` для тонкой плёнки `fill < 0.5`, `SheetRunoffBoost = 0.40`.
- Если `v_slope > |V_flux_horizontal|`, к вектору скорости добавляется превышение вдоль направления стока; итог ограничен `MaxFlowSpeedCmS` (600 cm/s), затем обычное сглаживание `VelocitySmoothing = 0.35` (инерция/импульс). Спокойное озеро: `dh_down ≈ 0` → `V = 0` (ветровые волны не влияют на sim-поток).
- Направление стока = направление максимального перепада свободной поверхности + дна (по 4 соседям, детерминированный порядок +X,−X,+Y,−Y).

### 3.2 Аэрация / пена / турбулентность и «rapids»
Поле `FCell::Aeration` (0..1) и `FCell::ImpactSpeed` (cm/s) — производные, коммитятся каждый шаг в `UpdateFlowFields`:
- целевая аэрация = max(источник всплеска, `clamp((dh_down − 8)/(35−8))`, `clamp((speed − 140)/(420−140))`, 1 при `CF_Waterfall`);
- спад экспоненциальный: `A ← max(target, A·exp(−dt/τ))`, `τ = AerationDecaySeconds = 1.2 s`; ниже 0.002 → 0.
- `CF_Rapids` (бит флага) выставляется при `A ≥ RapidsAerationThreshold = 0.45` (экспортируется как `bRapids`).
- `Legacy CF_Waterfall` detection/thresholds не менялись (`WaterfallMinFluxCm3`, `WaterfallLateralHeadCm`).

### 3.3 Водопады и plunge-pool
- При вертикальном переносе вниз `Dv ≥ WaterfallMinFluxCm3` (и при боковом сливе через уступ `|dh| > WaterfallLateralHeadCm` в почти пустую клетку):
  `v_impact = min(MaxImpactSpeedCmS, sqrt(2·g·drop))`, `drop = H(донор) − H(приёмник)`, `MaxImpactSpeedCmS = 1600`, порог записи `MinImpactSpeedCmS = 90`.
- При `v_impact ≥ 90` и `drop > 20 cm` клетка-приёмник (plunge pool) получает `AerationNext = PlungeAeration = 1.0` — пена/турбулентность у основания водопада затухает с τ = 1.2 s.
- `ImpactSpeed` затухает с тем же τ, экспортируется в `FExoWaterCellView::ImpactSpeedCmS`, `FExoWaterQueryResult::ImpactSpeedCmS`, `FExoWaterFlowSample::ImpactSpeedCmS` (рендер/аудио/брызги могут использовать как скорость удаления для миста/звука).
- При засыпании колонки (скорость < 20 cm/s) `Aeration`, `ImpactSpeed`, `CF_Rapids` обнуляются.

### 3.4 Волны (озёра / широкая спокойная вода) — `ExoWaterWaves.h` + `ExoWaterSimulation.cpp`
- Глобальная энергия ветра `WaveEnergy01 ∈ [0,1]` (в тике, `UpdateWaves`): цель `WindEnergyTarget(v_wind)` = `clamp((v_wind − 150)/(1400−150), 0, 1)`; `v_wind` из `UExoWindSubsystem::GetWindState().SpeedMetersPerSecond·100` (override cvar `Exo.Water.WaveWindSpeed ≥ 0`). Релаксация: attack τ=2.5 s, release τ=6.0 s (`RelaxEnergy`, dt clamp 0..0.5). Штиль → энергия → 0, озеро зеркальное.
- `GetSurfaceWaveAt(X, Y, TimeSeconds=-1)` (Time<0 — внутренние часы `WaveClockSeconds`): только для стоячей воды (`Lake` или body 0 со скоростью < 25 cm/s); 3 синусоиды (λ = 14 м, 7.6 м, 4.1 м; амплитуды 0.55/0.28/0.17 от базовой, ω = sqrt(g·k)), направление по ветру + пересекающиеся свеллы; амплитуда `BaseHeightCm` (`Exo.Water.WaveHeightCm`, default 6, max 9) × `Energy` × `DepthFade(depth)` (`1` при глубине ≥ 120 см, `0` при ≤ 10 см — затухание у берега).
- Глобальная рябь от ударов: `AddWaterRipple(Pos, Strength, Radius)` (до 32 колец, кольцевой буфер), `InjectWater` автоматически ставит рябь; кольцо расширяется 420 cm/s, `λ = clamp(Radius·0.28, 80..420)`, амплитуда `RippleCm` (default 3, max 9) × strength, exp-затухание 1.6 s, снимается при возрасте > 3τ. `bRipple` в сэмпле.
- `Sanitize`: |Height| ≤ 9 cm, |Slope| ≤ 0.35, всё finite. `Foam01` — производный гребень/белая пена.
- Буйность по умолчанию использует среднюю поверхность (волны — opt-in через `GetSurfaceWaveAt`), существующие тесты не затронуты.

### 3.5 Течения и запросы (API для WATER-VIS / VEH-CORE)
- `bool UExoWaterSubsystem::GetFlowAt(const FVector& WorldPosCm, FExoWaterFlowSample& Out)` — скорость (см/с), speed, `Aeration01`, `ImpactSpeedCmS`, `bWaterfall`, `bRapids`, поверхность, глубина, BodyType/RegionId; вне активных регионов — baseline (скорость = FlowDir·FlowSpeed, аэрация 0).
- `FExoWaterWaveSample UExoWaterSubsystem::GetSurfaceWaveAt(float XCm, float YCm, float TimeSeconds = -1.f)`.
- `void UExoWaterSubsystem::AddWaterRipple(const FVector& WorldPosCm, float Strength01 = 1.f, float RadiusCm = 900.f)`.
- `float UExoWaterSubsystem::GetWaveEnergy01() const`.
- `FExoWaterCellView` / `FExoWaterQueryResult`: +`Aeration01`, `ImpactSpeedCmS`, `bRapids` (и `WaveEnergy01` в cell view).
- `GetColumnSurface`: `OutSpeedCmS` = горизонтальная величина скорости (sqrt(vx²+vy²)); семантика и сигнатура сохранены. `QueryWaterAt`: `FlowSpeedCmS` по-прежнему полная величина |V| (включая вертикальную на водопадах).
- `ExoWaterPhysics::ComputeCurrentPushForce(Body, BodyVel, Flow, SubmergedFraction, CurrentPushGain, TurbulenceLiftCmS2, OutForce)`:
  `F = Mass·Gain·sf·(V_water − V_body) + (0,0, Mass·Lift·Aeration01·sf)`, ограничение |F|/Mass ≤ 2000 cm/s²; 0 если не в воде. `UExoWaterBuoyancyComponent` уже тянет тела течением через относительную скорость drag.

## 4. Детерминизм, сохранения, репликация
- Все новые поля (`Aeration`, `ImpactSpeed`, `CF_Rapids`, `CF_EventPending`) — производные/scratch: не входят в `DeltaVolumes`/`CaptureChunkDelta`/события; после загрузки дельты они пересчитываются за 1–2 шага. Массовый ledger не затронут (все старые проверки массовой ошибки ~1e-9…1e-4 cm³ и уровни совпали).
- Потоки/аэрация/impact — чистая функция состояния и детерминированного порядка обхода; тест «две одинаковые симуляции → бит-идентичное состояние после 120 шагов (Volume, Vel, Aeration, ImpactSpeed, Flags)» проходит.
- Клиентское применение событий и формат RPC не менялись (`ClearPendingEvents` — внутренняя замена `unordered_set` на вектор).

## 5. Новые cvars / команды
| Cvar / команда | Default | Значение |
|---|---|---|
| `Exo.Water.Waves` | 1 | Ветровые волны + рябь на озёрах (0 = плоско) |
| `Exo.Water.WaveWindSpeed` | −1 | Override скорости ветра (cm/s) для волн; <0 — из `UExoWindSubsystem`; 1400 = полная энергия |
| `Exo.Water.WaveHeightCm` | 6 | Максимальная высота ветровой волны (clamp 0..9) |
| `Exo.Water.WaveRippleCm` | 3 | Максимальная амплитуда кольца-ряби (clamp 0..9) |
| `Exo.Water.StatsInterval` | 0 | Периодический лог `ExoWaterSimStats` каждые N с (0 = выкл) |
| `Exo.Water.Stats` (команда) | — | Разовый лог `ExoWaterSimStats`: avgTick/peakTick/avgStep ms, steps/tick, stepsTotal, fluent/pending, колонки, waterCells/falls, activation/river/region/eventFlush ms, eventsEmitted, dirtyRenderChunks, waveEnergy, ripples, massErr, budget |

Телеметрия также доступна через `FExoWaterStats` (`GetStats()`): `AvgSimMs`, `PeakSimMs`, `AvgStepMs`, `LastSimMs`, `SimStepsLastTick`, `SimStepsTotal`, `FluentCells`, `PendingFluentCells`, `ActiveRegions`, `PendingColumns`, `LastActivationMs`, `LastRiverTickMs`, `LastRegionMs`, `LastEventFlushMs`, `EventsEmitted`, `DirtyRenderChunks`, `WaveEnergy01`, `ActiveRipples`.

## 6. Селфтесты
`ExoWaterSim::SelfTests` (объявлен в `ExoWaterSimulation.h`, реализован в `ExoWaterSimulation.cpp`, врезан в `ExoSelfTestCommandlet.cpp`):
- **slope**: канал с уклоном (ступени 1 м каждые 3 клетки) vs плоский бассейн: скорость на уклоне > 1.35× плоской и > 20 cm/s; ограничение `MaxFlowSpeedCmS`; все поля finite; плоский бассейн спокоен (`Aeration < 0.05`).
- **waterfall**: падение в шахту: `CF_Waterfall` хотя бы на 1 шаге, `ImpactSpeed` в [90, 1600] cm/s, аэрация plunge-pool ≥ 0.5, держится пока есть приток, ledger error < 100 cm³.
- **constriction/channel**: открытый канал сохраняет массу; проверка `ConstrictionBoost` в [0.2, 0.6] и gain > 1.1.
- **waves**: энергия при ветре 1200 cm/s набирается (> 0.5·target за 5 с), затухает до < 0.05 за 30 с при штиле; штиль → 0; 64 сэмпла в границах height ≤ 9 / slope ≤ 0.35; полная энергия даёт |height| > 0.5; затухание у берега (глубина 500 vs 25 см, 5 см → 0); нулевая энергия → идеально плоско.
- **ripple**: кольцо стартует с видимой амплитудой, локально в t=0, ограничено силой (≤ 3 см), затухает, снимается после 3τ.
- **determinism/conservation/bounds/stats**: две одинаковые ступенчатые симуляции (9 колонок, водопадные ступени) бит-идентичны через 120 шагов; ledger error < 100 cm³; счётчики (columns=9, cells, waterCells, waterfalls, sleeping) осмысленны; все клетки: speed ≤ MaxFlowSpeed, aeration ∈ [0,1], impact ≤ cap, finite.
- **idle/dormant**: озеро 3 м глубиной, 1024 колонки: fluent ≤ 1224 (поверхность + горизонтальный берег), засыпает ≤ 12 шагов, `IsIdle`, ledger error < 1, сон не растит fluent.

Offline harness `Tools/WaterHarness/build_and_run.ps1`: **ALL TESTS PASSED (0 failures)** (обновлены только 2 ожидания размера fluent-множества, см. §1).

## 7. Проверка сборки / selftest (финальный прогон)
- Editor build `ExoWorldEditor Win64 Development` (`Build.bat … -WaitMutex -FromMsBuild -NoHotReload`): **Succeeded** (библиотека `Binaries/Win64/UnrealEditor-ExoWorld.dll` перелинкована после последних правок; один промежуточный прогон падал на `LNK1104` из-за параллельной сборки другого агента, повтор — Succeeded).
- Headless `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash`: **899 checks, 5 failures**. Все 5 красных строк — vehicle-тесты (`Stage 5.6/5.8 vehicle: braking`, `Stage 5.9 vehicle reverse interlock / bumps / 15 deg slope / water (ford + bank exit)`) из параллельно редактируемого VEH-CORE (`Construction/*`), не из WATER-SIM. Все проверки `ExoWaterSim::SelfTests` (Stage 5.9 slope / waterfall / channel+constriction / waves / ripple / determinism / conservation / bounds / stats / dormant+idle) и Stage 5.2 rivers (включая suppress/restore: speed 117.27 → 0.00 cm/s) — PASS.
- Offline harness `Tools/WaterHarness/build_and_run.ps1`: **ALL TESTS PASSED (0 failure(s))**; Test 10 (9 колонок, 40 м озеро, 368 640 водных клеток): **0.26–0.29 ms/шаг** (было 3.02 ms/шаг, ~10×), Test Performance (9 колонок, бассейн 9216 клеток): 0.69–0.77 ms/шаг (было 2.46 ms/шаг, ~3.2×).
- В процессе работы над WATER-SIM один раз всплыла регрессия существующего теста `Stage 5.2 rivers: suppressing the baseline source` (скорость в осушенной клетке застывала 76 cm/s): исправлено в `PruneFluent` (сухая воздушная клетка, выпадающая из фронта, обнуляет Vel/Aeration/ImpactSpeed/CF_Rapids/CF_Waterfall) — тест снова PASS (0.00 cm/s).

## 8. Не проверено в рантайме / ограничения и тюнинг
- Windowed `-game` QA не запускался (не разрешено); визуальное влияние волн/аэрации/пены зависит от WATER-VIS (материалы/WPO читают новые поля через `GetSurfaceWaveAt` / `FExoWaterCellView`).
- Числа ускорения сняты на offline-бенчмарке ядра с синтетическим хостом; в игре добавляются `QueryTerrain` (SDF+hydrology) при активации колонок, `ExoRiver::OnWaterTick` и flush событий — они теперь измеряются по фазам в `ExoWaterSimStats` (activation/river/region/eventFlush ms).
- `MarkRenderChunk` по-прежнему вызывается при изменении объёма клетки > `RenderDeltaThresholdCm3` (0.5 cm³) и при смене waterfall/rapids; рендерер сам отсекает неизменившиеся квантованные входы (OPT-WORLD InputHash). Дополнительное квантование сигнала грязности не делалось, чтобы не пропустить визуально значимые изменения.
- Волны — только визуально/опционально для буйности (`GetSurfaceWaveAt`), на среднюю поверхность/массу не влияют; рябь общая (не по регионам). Пороги аэрации/уклона — тюнинг `FTuning` (`SlopeSpeedFactor`, `ConstrictionBoost`, `SheetRunoffBoost`, `Aeration*`, `AerationDecaySeconds`, `PlungeAeration`, `RapidsAerationThreshold`).
- В `ExoWaterSim::SelfTests` тест «constriction» проверяет константу усиления и открытый канал; отдельный замер ускорения именно в узком месте (стены внутри русла) в pure-core тесте не выделен (сужение покрыто формулой и общим slope-тестом).
- Тест `WaterTerrainChanged` на клиенте по-прежнему обходит (2R+1)³ клеток с `FindActiveCell` — не оптимизировался (редкое событие).
