# STAGE 3.1 PERFORMANCE — пресеты качества, 100 FPS @ 1080p на Medium, поиск узких мест и статтера

Задача (жалоба пользователя): «На мощном ПК подлагивает и максимум 50 FPS в 1080p — найди причину и исправь,
проведи мощную оптимизацию; нужно добиться стабильных 100 FPS в средних настройках. Склоняюсь к растительности.»

Итог на машине разработки (RTX 2070 SUPER 8 GB, i5-13490F, 1920×1080 windowed, seed 12346, `ResetSave=1`,
одиночное окно, без параллельных UE-процессов):

| Пресет (1080p, спавн Plains −40100, 19300) | Среднее | FPS | 1% low | Кадры >16.7 мс | Кадры >25 мс | max |
|---|---:|---:|---:|---:|---:|---:|
| **High** (прежний default, Stage 3 look) | 17.9 мс | **55.8** | 47–53 | ~100 % | 0–1 / 3 с | 21–25 мс |
| **Medium (новый default)** | **9.84 мс** | **101.6** | **81–97** (ср. 87.8) | **5 из 3359 (0.15 %)** | **0** | 20.2 мс |
| Medium, вид у реки (`ExoWaterRiver`) | 8.4 мс | **118.6** | 100–111 | 0 | 0 | 9–15 мс |
| Medium, ходьба 3 с + остановка | 8.6–10.5 мс | 95–116 | 45–69 в момент пересечения границы чанка; 81–96 стоя | 4–15 / 3 с при стриминге | 1–2 / пересечение | 25–35 мс |
| **Low** | 7.8 мс | **128** | 99–115 | 0–1 / 3 с | 0 | 12–17 мс |

Т.е. **Medium = 101.6 FPS в среднем на 1080p при 100 % разрешении рендера** (+82 % к прежнему default: 55.8 → 101.6),
High остался прежним «богатым» видом (Lumen SPG + отражения + TSR + volumetric fog), Low — для слабых ПК.
Картинка остаётся чёткой: `r.ScreenPercentage=100`, без dynamic resolution, sharpen 0.8, без film grain.

---

## 1. Что было причиной 50 FPS в 1080p

Замеры `stat gpu` / `ExoPerf` на 1080p (RTX 2070 SUPER):

1. **Деревья — главный потребитель.** Скрытие деревьев (`ExoVegDensity 0 1 1`) на том же 1080p-виде с TAA:
   **13.0 мс → 8.3 мс (−4.7 мс, 77 → 120 FPS)**. Вклад деревьев (Nanite-хвойные Frostscape + Nanite-лиственные):
   `Nanite VisBuffer` +1.8 мс (2.68 против 0.89), `Shadow Depths` +1.35 мс (2.36 против 1.01),
   `LumenScreenProbeGather` +0.7 мс, `RenderDeferredLighting` +1.0 мс. Трава после v4-мешей (40–69 тр. detailed / 9–11 low),
   far-материалов `M_ExoGrassFar` (1 сэмпл, без WPO) и Medium-плотности стоит всего **~0.25 мс** на 1080p (скрытие травы:
   13.00 → 12.75 мс), кусты ~0.3 мс. Пользователь прав, что дело в растительности — но в деревьях и в дорогом AA/Lumen,
   а не в траве.
2. **TSR на 1080p: 2.4 мс** (15.38 → 13.00 мс при переходе на TAA, 65 → 77 FPS). В `stat gpu` TSR-проходы на 1080p
   занимали ~2.8 мс + раздували `Postprocessing`.
3. **Lumen GI в High-режиме (Screen Probe Gather)**: ~2.5–4 мс на 1080p (даже при DownsampleFactor 64/128, radiance
   probe 4/8, budget 10 — все SPG-настройки дают 0, стоимость фиксированная). Полное отключение Lumen GI экономит 2.5 мс,
   но делает затенённый лес/листву почти чёрными и «плоскими» (проверено визуально) → для Medium оставлен Lumen GI на
   дешёвом пути **Irradiance Field Gather (`r.Lumen.FinalGatherMethod 0`, −1.5 мс)** + отключены Lumen-отражения.
4. **VSM**: High-настройки (bias 0, SMRT 4×2, 4096 страниц, полный набор Nanite-теней) ≈ 2.4–3.2 мс `Shadow Depths` +
   0.4 мс `ShadowProjection`. Отключение VSM (CSM) **хуже** на +3.1 мс и даёт скачок 124 мс при переключении.
   Рабочий рычаг — `ResolutionLodBiasDirectional 0.5 → 2.0` (−0.97 мс).
5. **High-пресет в 1080p** складывается из: TSR (+2.4) + Lumen SPG (+1.5 к IFG) + VSM bias 0 (+1.0) + MPE 1.5 (+0.35) +
   ViewDistanceScale 1.0 (+0.7) + плотная трава/кусты/деревья + vol fog + вода High → 17.9 мс (55.8 FPS). Ровно то, что
   видел пользователь («максимум 50 FPS в 1080p»).

## 2. Рычаги (A/B на 1080p, один процесс, спавн, RTX 2070 SUPER)

Базовый замер для таблицы — Medium-черновик v2 (Lumen SPG 64/8, VSM bias 0.5, viewScale 0.8, TSR): 15.38 мс (65 FPS).
Все пары «изменил → вернул» соседние по времени.

| Рычаг | Δ GPU/кадра | Результат | Решение |
|---|---:|---|---|
| `r.AntiAliasingMethod 4 → 2` (TSR → TAA) | **−2.38 мс** | 15.38 → 13.00 (77 FPS) | **Medium/Low = TAA**, High/Ultra = TSR |
| `r.Lumen.FinalGatherMethod 1 → 0` (SPG → Irradiance Field Gather) | **−1.50 мс** | 12.93 → 11.45 (87 FPS) | **Medium = IFG (Lumen GI остаётся)** |
| `r.Lumen.DiffuseIndirect.Allow 1 → 0` | −2.5 мс | 15.34 → 12.89 | отклонено: лес в тени чёрный, «плоско» (Low) |
| `r.Shadow.Virtual.ResolutionLodBiasDirectional 0.5 → 1 → 2 → 4` | −0.62 / **−0.97** / −0.94 | 13.0 → 12.38 / 12.03 / 12.06 | **Medium = 2.0** (дальше насыщение) |
| `r.Shadow.Virtual.Enable 0` (CSM) | **+3.1 мс** | 15.4 → 18.5 + скачок 124 мс | VSM остаётся везде |
| `r.Nanite.MaxPixelsPerEdge 1.5 → 3.0 → 6.0` | **−0.33** / −0.44 мс | 13.0 → 12.67 / 12.56 | **Medium = 3.0**, Low = 4.0 |
| `r.ViewDistanceScale 0.8 → 0.65 → 0.6 → 0.5` | −0.22 / −0.55 / −1.28 мс | 13.0 → 12.78 / 11.72 (85 FPS) | **Medium = 0.6**, Low = 0.5 |
| `r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget 400 → 100` | −0.3 мс | 11.76 → 11.46 | Medium = 100 |
| `r.Lumen.TraceMeshSDFs 0` | −0.47 мс | 13.0 → 12.53 | опционально; не включено (риск светлых «протечек» сквозь кроны) |
| `r.LumenScene.DirectLighting.UpdateFactor 64 → 256` | −0.11 мс | | Medium = 64 |
| `r.Lumen.Reflections.Allow 1 → 0` | −0.17 мс | | Medium = 0 (SSR fallback), High = 1 |
| `Exo.Water.Render 0` на спавне (воды в кадре нет) | −0.04 мс | | — |
| `r.BloomQuality 0`, `r.EyeAdaptationQuality 0`, `r.Tonemapper.Quality 0`, `PostProcessing.DownsampleChainQuality 0` | 0.00 | | не трогаем (качество бесплатно) |
| `Shadow MaxPhysicalPages 1024`, `CoarsePagePixelThresholdDynamicNanite 16/32`, `SMRT RayCount 0`, `ProjectionMethodDirectional 1` (PCSS) | 0.00 | | без эффекта на 1080p |
| `SPG DownsampleFactor 128`, `RadianceCache.ProbeResolution 4`, `TracingOctahedronResolution 4`, `NumProbesToTraceBudget 10` | 0.00 | | SPG-стоимость фиксированная на 1080p → заменена на IFG |
| `r.ScreenPercentage 75` | −3.6 мс | 84.6 FPS | **отклонено** — чёткость важнее, 100 % остаётся |
| `ExoVegDensity 1 1 0` (скрыть траву) | −0.25 мс | 12.75 | трава больше не узкое место |
| `ExoVegDensity 1 0 1` (скрыть кусты) | −0.3 мс | 12.75 | |
| `ExoVegDensity 0 1 1` (скрыть деревья) | **−4.7 мс** | 8.3 (120 FPS) | главный вклад; см. §1 и §6 |

Итог комбинации для Medium (измерено в чистых прогонах): TAA + IFG Lumen + bias 2.0 + MPE 3.0 + viewScale 0.6 +
без volumetric fog + вода quality 1 + Medium-плотность растительности (0.8/0.85/0.75, LOD 80/185/36/95/16/38 м × 0.6).

### `stat gpu` (1080p, Medium-черновик v2 с TSR, 15.00 мс)

`RenderDeferredLighting 3.99` · TSR+Postprocessing 2.92 + 2.76 · `Nanite VisBuffer 2.68` · `Shadow Depths 2.36` ·
`LumenScreenProbeGather 2.39` · `Basepass 0.78` · `NaniteBasePass 0.64` · `Lights 0.56` · `LumenSceneLighting 0.52` ·
`ShadowProjection 0.42` · `LumenSceneUpdate 0.20` · остальное < 0.2.

### `stat gpu` (1080p, TAA, тот же мир БЕЗ деревьев, GPU Total 8.06 мс — для разложения стоимости деревьев)

`RenderDeferredLighting 2.95` · `LumenScreenProbeGather 1.69` · `Shadow Depths 1.01` · `Nanite VisBuffer 0.89` ·
`Postprocessing 0.86` · `Basepass 0.50` · `Lights 0.40` · `LumenSceneLighting 0.40` · `ShadowProjection 0.34` ·
`TAA 0.27` · `NaniteBasePass 0.22`.

### Что именно изменено в итоге (Medium vs прежний High)

| Параметр | High (Stage 3 look) | Medium (новый default) | Low |
|---|---|---|---|
| `r.AntiAliasingMethod` | 4 (TSR) | **2 (TAA)** | 2 (TAA) |
| `r.Lumen.DiffuseIndirect.Allow` / `FinalGatherMethod` | 1 / 1 (SPG) | **1 / 0 (IFG, budget 100)** | 0 / 0 (Lumen off) |
| SPG Downsample / RadProbe / Adaptive / Budget / Oct | 32 / 16 / 4 / 100 / 8 | 64 / 8 / 0 / 50 / 6 (на случай возврата SPG) | — |
| `r.Lumen.Reflections.Allow` / Downsample / FoliageRough | 1 / 2 / 0.1 | **0** (SSR 2) / 2 / 0.0 | 0 / 2 / 0.0 |
| `r.LumenScene.*` DirectLighting / Radiosity / CardMaxRes / Atlas | 32 / 64 / 512 / 4096 | 64 / 128 / 256 / 2048 | — |
| `r.Shadow.Virtual.Enable` / MaxPhysicalPages | 1 / 4096 | 1 / 2048 | 1 / 1024 |
| VSM LOD bias (Dir / Moving) | 0 / 0 | **2.0 / 2.0** | 2.0 / 2.0 |
| VSM SMRT Rays × Samples | 4 × 2 | 2 × 1 | 2 × 1 |
| `r.VolumetricFog` | 1 (16 px / 64 / 2) | **0** (height fog + aerial perspective остаются) | 0 |
| `r.BloomQuality` / `r.EyeAdaptationQuality` | 4 / 2 | 3 / 1 | 2 / 1 |
| `r.Nanite.MaxPixelsPerEdge` | 1.0 | **3.0** | 4.0 |
| `r.ViewDistanceScale` | 1.0 | **0.6** | 0.5 |
| `r.Streaming.PoolSize` | 4096 | 3072 | 2048 |
| Вода `Exo.Water.Quality` / Mist / RenderRadius | 2 / 1 / 2 | 1 / 1 / 2 | 0 / 0 / 1 |
| Плотность растительности (Tree/Shrub/Grass mul) | 1 / 1 / 1 (High = default switch) | 0.80 / 0.85 / 0.75 | 0.55 / 0.60 / 0.45 |
| LOD-дистанции (Tree / Shrub / Grass, см) × viewScale | 9500/22000 · 4200/11000 · 1900/5500 × 1.0 | 8000/18500 · 3600/9500 · 1600/3800 × **0.6** → 48/111 м · 21.6/57 м · 9.6/22.8 м | × 0.5 |
| Радиус обзора чанков (ExoChunkSubsystem) | 6 | 5 | 4 |
| Модель стоимости (спавн 1080p, RTX 2070 SUPER) | 17.9 мс (56 FPS) | **9.84 мс (101.6 FPS)** | 7.8 мс (128 FPS) |

Ultra = High с более плотным Lumen (SPG 16/32, adaptive 8, budget 150, reflections downsample 1, foliage roughness 0.4),
VSM bias −0.5, SMRT 8×4, volumetric fog 8 px / 128 Z, bloom 5, TSR RejectionAA 3, вода 3, viewScale 1.0.

> Примечание по Medium: `r.ViewDistanceScale 0.6` глобально масштабирует cull-дистанции HISM. Итоговые дистанции
> Medium (трава 9.6/22.8 м, кусты 21.6/57 м, деревья 48/111 м) визуально проверены на 1080p-скриншотах: трава в
> ближней зоне плотная, дальше — открытый луг с камнями/тёрфом и лес на горизонте; «пропадания» леса в кадре нет.
> Если H захочет отвязать Medium от глобального масштаба — рекомендации в §6.

## 3. Как переключать пресеты

* **URL:** `/Game/Maps/ExoWorld?SaveSlot=QA&ResetSave=1&Quality=Low|Medium|High|Ultra` (также `0..3`).
* **Командная строка:** `-Quality=High` (перекрывает URL).
* **Консоль/cvar (вживую, без перезапуска):** `Exo.Quality 0..3` или команда `ExoQuality low|medium|high|ultra`
  (рендер, вода и `UExoWorldSettings::Quality` применяются сразу; радиус стриминга чанков и плотность/дистанции
  растительности для уже загруженных чанков подхватываются при следующем стриминге/перезагрузке мира).
  `ExoQuality.Report` пишет в лог текущий пресет и эффективные значения ключевых cvar.
* **По умолчанию:** `UExoWorldSettings::Quality = Medium` (`Source/ExoWorld/Core/ExoWorldSettings.h`).
  Прежний High-вид доступен как `?Quality=High`.
* Приоритет: `Exo.Quality (0..3)` > URL / `-Quality=` > `UExoWorldSettings::Quality`.
* `Config/DefaultEngine.ini` `[SystemSettings]` теперь содержит **Medium-baseline** (движок стартует сразу в Medium,
  без переключения проходов на `BeginPlay`); таблицы пресетов — в `Source/ExoWorld/Rendering/ExoQualitySubsystem.cpp`
  (`GCVarsLow/Medium/High/Ultra` + `GCommonCVars`), их надо держать синхронно с ini.

## 4. Реализация (файлы этого прохода)

| Файл | Что сделано |
|---|---|
| `Source/ExoWorld/Rendering/ExoQualitySubsystem.h/.cpp` (новые) | `UExoQualitySubsystem : UTickableWorldSubsystem`: таблицы cvar для Low/Medium/High/Ultra (применяются с приоритетом `ECVF_SetByConsole`, поэтому перекрывают `[SystemSettings]`/scalability, но консольные правки после применения работают), вода (`Exo.Water.Quality/Mist/RenderRadius` + `ExoWaterQuality`), запись пресета в CDO `UExoWorldSettings::Quality`; live-поллинг `Exo.Quality`; команды `ExoQuality`, `ExoQuality.Report`, `ExoPerfLog`; логгер времени кадра `Exo.PerfLog` (окно `Exo.Perf.LogInterval`, по умолчанию 3 с; `-ExoPerfLog` в командной строке): avg/1% low/p95/p99/p99.9/max, счётчики спайков >16.7/>25/>33 мс, GT/RT/RHI мс из `RenderTimer.h`, размер вьюпорта, `viewDistanceScale` → строка `LogExoRender: ExoPerf: ...` + CSV `Saved/Profiling/ExoPerf.csv`. |
| `Source/ExoWorld/Gameplay/ExoGameMode.h/.cpp` | Разбор `?Quality=` и `-Quality=` в `ResolveConfiguration`, запись в CDO `UExoWorldSettings::Quality` до `InitializeWorld` (чтобы радиус чанков и плотность/дистанции растительности генерировались под пресет), лог `quality=Medium (option)`, геттер `GetConfiguredQuality()`. |
| `Source/ExoWorld/Core/ExoWorldSettings.h` | `Quality = EExoQualityPreset::Medium` (было High). |
| `Source/ExoWorld/Vegetation/ExoVegetationWorldActor.cpp` (точечная правка, K-правки Frostscape не тронуты) | Low-LOD компоненты травы получают `MI_Grass_<meadow|tall|dry>_far` (K: `M_ExoGrassFar`, 1 сэмпл base-color/opacity, без normal/ARM/subsurface и без WPO) + `SetEvaluateWorldPositionOffset(false)`; при отсутствии ассета — тихий fallback на near-материал. Всем grass-компонентам `bAffectDynamicIndirectLighting = false` (трава не попадает в Lumen surface-cache карточки). Лог: `far grass component 'grass_meadow' uses ...`. |
| `Config/DefaultEngine.ini` | `[RendererSettings]`: `r.AntiAliasingMethod=2`, `r.Streaming.PoolSize=3072`, `r.VolumetricFog=0`; `[SystemSettings]`: Medium-baseline целиком (см. §2/§3) + `Exo.Water.Quality=1`, TSR-параметры для High/Ultra. |
| `RENDERING_QUALITY.md` | Добавлен раздел «Stage 3.1 addendum» (новые дефолты, ссылка сюда); таблицы Stage 2.5 остаются описанием High-пресета. |
| `STAGE_3_1_PERFORMANCE.md` | Этот файл. |

Проверки: UBT `ExoWorldEditor Win64 Development` — Succeeded; `ExoSelfTest` — **90 проверок, 0 ошибок** (exit 0,
с Medium по умолчанию); все пресеты запущены вживую на 1080p (`Medium` ×2 прогона + ходьба, `High`, `Low`, `Medium`+река).

## 5. Статтер / «подлагивает»

Логгер `ExoPerf` (CSV `Saved/Profiling/ExoPerf.csv`, копии: `agentM_hd_med4.csv`, `agentM_hd_low1.csv` в
`%TEMP%\opencode`) на 1080p Medium:

* **Стоя на спавне:** 11 окон / 3359 кадров: avg 9.84 мс (101.6 FPS), 1% low 80.8–97, кадров >16.7 мс — 5 (0.15 %),
  >25 мс — 0, >33 мс — 0, max 20.2 мс. GT 3.8–4.1 мс, RT ≈ кадр (GPU-bound), RHIT 1.7–2.0 мс.
  В 12-минутной сессии на месте — единичные спайки 70–75 мс раз в несколько минут и редкие 22–27 мс; периодичности
  «каждые 20 с» (автосейв) в CSV **не обнаружено**.
* **В движении (W 3 с):** среднее 8.6–10.5 мс (95–116 FPS), но **при пересечении границы чанка** — 1–2 кадра 25–35 мс
  (1% low окна падает до 45–69 FPS); шаг назад через границу — 5 кадров >25 мс, 2 >33 мс, max 42.6 мс, GT в этом окне
  в среднем 6.07 мс. После остановки — снова 9.6–9.7 мс, 1% low 81–96, 0–2 спайка >16.7 мс.
  Т.е. остаточный «лаг» — это **микро-фризы на стриминге чанков** (применение меша террейна + добавление/удаление
  HISM-инстансов растительности на game thread при входе в новый столбец чанков), а не рендер.
* Первые ~5 с после старта мира: 18–19 мс и отдельные кадры 35–137 мс (компиляция PSO/шейдеров, первичная генерация
  и стриминг) — ожидаемо для `-game` запуска без прогретого кэша.

## 6. Рекомендации другим агентам / интегратору

1. **A8 / H — стриминг чанков (остаточные спайки 25–43 мс при пересечении границы чанка):**
   * применять не более 1 чанка (террейн + растительность) за кадр во время движения и разносить землю и растительность
     по разным кадрам; `MaxChunkApplyPerTick` для Medium можно оставить 2 только когда игрок стоит;
   * в `AExoVegetationWorldActor::Add{Tree,Shrub,Grass}Visuals` добавлять инстансы батчем (`Comp->AddInstances(Transforms, false, /*bWorldSpace*/ true)` на чанк) вместо поштучных `AddInstance` (сейчас на чанк ~1.5–2 тыс. вызовов) — зеркало `IndexToHandle` обновляется одним блоком;
   * генерацию гидрологии/оверлея чанка — не в кадре применения; предварительный нагрев PSO для новых мешей при загрузке.
2. **H (`ExoVegetationSubsystem.cpp`) — опционально, отвязать Medium от глобального `r.ViewDistanceScale`:**
   для Medium явно: `TreeMul 0.70, ShrubMul 0.70, GrassMul 0.60`; LOD `Tree 5000/11000`, `Shrub 2200/5800`,
   `Grass 1000/2300` см (эквивалент текущих ×0.6, но без влияния на другие системы). Сейчас уже работает через
   `r.ViewDistanceScale=0.6` (менять не обязательно).
3. **K:** `MI_Grass_meadow_far / MI_Grass_tall_far / MI_Grass_dry_far` подключены и работают (лог при старте).
   Менять ничего не нужно; при смене near-текстур/оттенков травы держать far-MI в тон.
4. **I:** v4-меши травы (40–69 тр. detailed, 9–11 low) в игре; дальнейшее облегчение не требуется.
5. **A9:** Medium → `ExoWaterQuality 1`, `Exo.Water.Mist 1`, `Exo.Water.RenderRadius 2`; на телепорт-виде к реке
   (`ExoWaterRiver`, Pos −40700,16300) вода в кадр не попала, отдельно её вид на Medium не проверялся — стоит глянуть
   озеро/реку на Medium при финальном QA. Стоимость воды на спавне ≈ 0.
6. **Интегратору:** default теперь Medium (100 FPS @ 1080p на RTX 2070 SUPER); для прежнего «богатого» вида —
   `?Quality=High`; на «мощном ПК» пользователя Medium даст заметно больше 100 FPS. Если нужен запас в Medium сверх
   текущих 101.6 FPS: `r.Lumen.TraceMeshSDFs 0` (−0.47 мс, проверить кроны на просвет) или `r.ViewDistanceScale 0.55`.

## 7. Скриншоты и артефакты (1080p)

Каталог `C:\Users\vital\AppData\Local\Temp\opencode\qar\`:

| Файл | Содержание |
|---|---|
| `hd_med4_spawn.png` (+ `_small.png`, `hd_med4_spawn_client.png`) | **Medium (default), 1080p, спавн Plains**: HUD FPS 103, `stat unit`: Frame 9.70 / GPU 9.26 мс, RenderRes 100.0 % (1920×1080). |
| `hd_med4_walk1.png`, `hd_med4_back.png` | Medium после ходьбы (FPS 101–114, вид в кроне/под деревом). |
| `hd_river1.png` (+ `_small.png`) | Medium, вид после `ExoWaterRiver` (луг/холм/деревья): HUD 116, GPU 7.86 мс. |
| `hd_high1.png` (+ `_small.png`) | High, 1080p: HUD 55 FPS, Frame 17.74 / GPU 17.27 мс, трава 92 207 инст. |
| `hd_low1.png` (+ `_small.png`) | Low, 1080p: HUD 126 FPS, Frame 7.89 / GPU 7.45 мс, трава 26 447 инст. |
| `hd_med2_statgpu_crop.png`, `hd_med2_notrees_statgpu_all_crop.png` | `stat gpu` разложения (Medium-черновик с TSR; тот же мир без деревьев). |
| `abhd_taa_base.png`, `abhd_taa_fg0.png`, `abhd_base_taa.png` | Сравнение TAA + SPG vs TAA + IFG (1080p), `hd_fg1_mid.png` / `hd_fg0_mid.png` — кропы крон. |
| `hd_taa_base_small.png`, `hd_ifg0_small.png` | Общие виды 1080p при A/B. |
| `hd_med1_a.png` / `hd_med1_b.png` | Первый черновик Medium с полностью выключенным Lumen (отклонён: тёмный лес) — для истории. |

Логи: `%TEMP%\opencode\hd_med4.log` (Medium 1080p + ходьба), `hd_river1.log`, `hd_high1.log`, `hd_low1.log`,
`hd_med3.log` (A/B-леверы), `m_selftest.log`. CSV: `agentM_hd_med4.csv`, `agentM_hd_low1.csv`.

## 8. Stage 4 addendum (Agent LF) — streaming hitch fix + Light Foliage vegetation

Summary (details: STAGE_4_VEGETATION.md): walking micro-stutters at chunk boundaries (1-2 frames
25-35 ms, up to 43 ms back-stepping) were caused by per-crossing bursts of chunk applies (terrain PMC
upload + collision cook + per-instance HISM AddInstance loops for 400-800 grass/shrub instances per
chunk + water hooks) and by unload bursts. Changes in LF-owned files:

- AExoVegetationWorldActor: batched HISM insertion (AddInstances once per species/variant/LOD group
  per chunk instead of one AddInstance per plant; handles mirrored in order).
- UExoChunkSubsystem: finished jobs go into an apply queue; at most ONE heavy chunk operation (apply
  or unload) per frame while the player is moving (MaxChunkApplyPerTick = 2 when idle); chunk unloads
  are likewise queued and budgeted; the streaming focus leads the pawn by up to 1 s (700 cm clamp) so
  the chunks ahead are generated/applied before the boundary crossing (LOD/Z-window/collision radius
  stay anchored to the actual focus chunk; integrator's hydrology Z-window + 3x3x2 focus fix kept).
- Old trees are no longer generated/rendered by the old vegetation system (ALDER owns Trees/).

Measurements (RTX 2070 SUPER, i5-13490F, 1920x1080 windowed, seed 12346, Medium preset = TAA, Lumen
IFG, viewScale 0.6, VSM bias 2.0; -ExoPerfLog; 3x hold w 6000 + 1x hold s 5000):

| Medium 1080p walking | Before (Stage 3.1 / old binary re-run) | After (Stage 4 LF) |
|---|---|---|
| avg walking frame | 8.6-11.8 ms (85-116 FPS) | **6.7-9.35 ms (107-149 FPS)** |
| 1% low while walking | 42-69 FPS | **86-115 FPS** |
| frames >16.7 ms | 8-12 per 3 s window | **0 (over ~28 s walking)** |
| frames >25 ms / >33 ms | 1-2 / 0-2 per crossing (max 42.6 ms; old-binary re-run 1-2 >25 ms per 3 s window, max 23-41.5 ms) | **0 / 0 (max 14.86 ms)** |
| game thread (GT) walking | 5.4-6.1 ms | **2.3-4.1 ms** |
| spawn standing | 9.84 ms = 101.6 FPS | **7.6-9.3 ms = 107-131 FPS** |

Startup (first ~8 s: shader/texture compile) still has heavy first frames (0.4-1 FPS for the first
frames, banner hides after ~8 s) — unchanged and outside chunk streaming. One isolated 80 ms frame
appeared >2 s after the last walk ended (idle/kill, other agent QA process running), not during
walking. Note: 3 other agents' UE processes were running during most of the session; the measured run
started in a quiet window (one other game process appeared 17 s later while loading), so numbers are
conservative.

**Integration issue found (UI-FOUNDATION, UI/*, not owned by LF):** UExoUISubsystem::StartGameplay()
pushes persisted display settings that override the quality preset: default .ViewDistanceScale=1.0,
.Shadow.Virtual.ResolutionLodBiasDirectional=0, .AntiAliasingMethod=4 (TSR) — Medium preset's
0.6 / 2.0 / TAA are lost and Medium 1080p drops to ~20-57 FPS (and 3-4 simultaneous UE instances
exhaust the 8 GB VRAM: "Video memory has been exhausted (232 MB over budget)"). For the measurements
above Saved/Config/WindowsEditor/GameUserSettings.ini [ExoWorld.Settings] was set to the Medium
equivalents (ViewDistance=0.6, ShadowQuality=0, AA=1); log then shows r.AntiAliasingMethod=2,
viewScale=0.6, VSM bias 2/2. UI should either default ViewDistance/AA/ShadowQuality to the current
preset or stop overriding the preset cvars.
