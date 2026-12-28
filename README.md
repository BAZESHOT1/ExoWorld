# ExoWorld — Stage 3 (ExoWorld Water Engine)

Процедурный разрушаемый мир на Unreal Engine 5.9 (C++): бесконечная детерминированная генерация по World Seed, гибридный SDF + material voxel-движок с собственным Surface Nets-мешером, геология и руды, копание произвольных форм, локальная устойчивость и обвалы, персонаж от первого лица, **процедурная растительность** (деревья, кустарники, трава), ветер, рубка топором и падение деревьев, потеря опоры после копания, зелёный turf-слой земли, объёмные материалы и освещение, **полноценная система воды** (детерминированные реки, ручьи, озёра и водопады + локальная консервативная 3D-симуляция: ямы заполняются, каналы меняют русло, дамбы задерживают поток, тоннели и пещеры затапливаются), плавучесть и плавание, туман над озёрами, сохранение изменений мира (v5) и авторитетный сетевой слой.

> Статус: Stage 1 (фундамент), Stage 2 (растительность), Stage 2.5 (визуальная/экологическая доводка) и **Stage 3 (вода + туман у озёр + спокойная ветровая анимация + мокрая земля/густая трава)** реализованы и проверены в движке. Растительность и часть визуала используют приобретённые пользователем паки **Frostscape** (хвойные Western Hemlock, папоротники, кусты), **FogArea** (анимированный туман `BP_FogArea`) и **PebblesStonePack** (PBR Wet Stony Grassland для turf-слоя); лиственные деревья/трава/кусты-фолбэки — процедурные. Подробности и лицензии — в [STAGE_2_ASSET_SOURCES.md](STAGE_2_ASSET_SOURCES.md), [STAGE_3_ASSET_SOURCES.md](STAGE_3_ASSET_SOURCES.md).

![Луг у леса (Stage 3)](Docs/Screenshots/10_spawn_meadow_stage3.png)
![Озеро с туманом](Docs/Screenshots/water_lake_final.png)
![Ручей в песчаной ложбине](Docs/Screenshots/water_river_stream.png)
![Вырубка на стволе](Docs/Screenshots/07_tree_chop_gash.png)
![Поваленное дерево](Docs/Screenshots/09_tree_felled.png)

## Быстрый старт

Требования: Unreal Engine 5.9 с компилятором C++ (Visual Studio 2022 Build Tools / MSVC 14.38+ и Windows SDK 10.0.26100; в этом окружении используется переносимый AutoSDK в `D:\BuildTools`, `Scripts/build.ps1` подставляет `UE_SDKS_ROOT`). Пак Frostscape уже лежит в `Content/Frostscape/` (не изменяется пайплайном; не распространяется под CC0 — это платный ассет пользователя).

```powershell
# Сборка редакторного модуля (Development Editor)
powershell -ExecutionPolicy Bypass -File Scripts\build.ps1 -Target Editor

# Запуск игры (standalone, seed и слот по умолчанию: 12346 / Stage2)
powershell -ExecutionPolicy Bypass -File Scripts\run_game.ps1

# Другой seed / чистый слот
powershell -ExecutionPolicy Bypass -File Scripts\run_game.ps1 -Seed 777 -SaveSlot MyWorld -ResetSave
```

`run_game.ps1` запускает `UnrealEditor.exe <project> /Game/Maps/ExoWorld?... -game -windowed -ResX=1600 -ResY=900`. Целевой `Binaries\Win64\ExoWorld.exe` собирается (`-Target Game`), но для автономного запуска без редактора нужен приготовленный/cooked контент (упаковка не выполнялась); для разработки используется `-game` через редактор.

### Выделенный сервер и подключение по IP / RadminVPN

```powershell
# Сервер (UDP 7777, headless -nullrhi)
powershell -ExecutionPolicy Bypass -File Scripts\run_server.ps1 -Seed 777 -SaveSlot NetTest -ResetSave

# Клиент: запустить обычный процесс и в консоли (~) выполнить
open 127.0.0.1          # или IP peer'а в RadminVPN / локальной сети
```

`ExoWorldServer` target присутствует в `Source/ExoWorldServer.Target.cs`, но установленная бинарная сборка UE 5.9 отказывается собирать `TargetType.Server`; поэтому сервер запускается редакторным бинарём в режиме `-server -nullrhi`.

### Сборка standalone `.exe` (лаунчер)

```powershell
powershell -ExecutionPolicy Bypass -File Scripts\package.ps1 -Config Development
# результат: Packaging\Development\Windows\ExoWorld.exe (+ pak/iostore рядом); лог: Saved\Logs\package_Development.log
```

Скрипт запускает `RunUAT BuildCookRun` (build + cook + stage + pak + iostore + archive) для карты `/Game/Maps/ExoWorld`; в сборку попадают паки пользователя, лежащие в `Content/` (Frostscape, FogArea, PebblesStonePack), поэтому готовый `.exe` предназначен для локального запуска владельцем (в публичный git бинарники и платные паки не входят — см. `.gitignore`).

### Headless-самотест

```powershell
& 'D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor-Cmd.exe' `
  'C:\Users\vital\OneDrive\Desktop\ExoWorld\ExoWorld.uproject' `
  -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput
```

Проверяет **72 утверждения**: материалы и геологию, детерминизм чанков, границы, Surface Nets (LOD0/LOD1), ориентацию граней/нормалей, копание через границы, идемпотентность, сохранение/загрузку (v1–v5, включая vegetation- и water-дельты), руды, устойчивость (обвал свода), инструменты, батчинг сети, реестр видов, детерминизм/уникальность ID/принадлежность чанкам/посадку на SDF-поверхность, плотность и корреляцию травы с маской зелени, строгое подмножество плотности, смешивание кустов, батчер и релевантность событий растительности, точку спавна, **9 проверок гидрологии Stage 3** (детерминизм и границы тайлов, наличие рек/ручьёв у спавна, корректность глубин/скоростей/RegionId, плоские озёра и отсутствие подъёма воды вверх по склону, список озёр, врезка русла в SDF — воздух над дном, твердь под дном, песок/почва на дне, берег выше воды, совпадение `SampleField` и детерминизм на швах, спавн вне воды/мокрых берегов). Ожидаемый результат: `Self-test finished: 72 checks, 0 failures`, код возврата `0`.

## Управление

| Ввод | Действие |
|---|---|
| W A S D | движение |
| Мышь | обзор |
| Space / Shift / Ctrl (C) | прыжок / бег / приседание |
| **ЛКМ** | в режиме **AXE** (по умолчанию) — рубить деревья и кусты; в режиме **MINER** — копать выбранным инструментом |
| **R** | переключить Axe ⇄ Mining |
| Q | сменить горный инструмент (Pulse Borer, Wide Bore, Tunnel Cutter, Directional Drill) и перейти в Mining |
| F | налобный фонарь (по умолчанию выключен в дневное время; F для пещер) |
| в воде: Space (вплавь) / Ctrl или C (нырять) | плавание: W следует за взглядом (в т.ч. под водой), Sprint быстрее; на мелководье — замедление и снос течением; выход на отлогий берег/подводную ступень |
| F1 / F3 / F4 | F1 — скрыть HUD; F3 — оверлей отладки; F4 — переключить вид отладки (0–9) |
| F5 / F12 / Esc | быстрое сохранение (хост/standalone) / скриншот / меню |

Консольные команды (`AExoPlayerController`): `ExoSeed <n>`, `ExoResetWorld <n>`, `ExoSave`, `ExoDig <radius>`, `ExoTool <0..3>`, `ExoDebugView <0..9>` (9 — вода), `ExoTeleport <X> <Y>`, `ExoSetTime <hour>`, `ExoHelp`; растительность: `ExoWind <dir> <strength>|clear`, `ExoVegDensity <tree> <shrub> <grass>` (0..1), `ExoFellNearest [yaw]`, `ExoVegInfo`, `ExoAxeTest`; **вода: `ExoWaterInfo`, `ExoWaterMass`, `ExoWaterFill`, `ExoWaterDrain`, `ExoWaterDam`, `ExoWaterUndam`, `ExoWaterGravity <0|1>`, `ExoWaterSpeed <scale>`, `ExoWaterForce`, `ExoWaterProbe <density>` (плавучесть), `ExoWaterLake` / `ExoWaterRiver` (телепорт к воде), `ExoWaterTest`, `ExoWaterQuality [0..3]`, `ExoWaterRenderStats`, `ExoWaterAtmosphereStats`**. Инженерные cvars: `Exo.Water.Render 0/1`, `Exo.Water.Mist 0/1`, `Exo.Water.RenderRadius`, `Exo.Water.Quality`.

## Что реализовано

### Мир и генерация (Stage 1 + Stage 2.5)
- Детерминированный генератор по `World Seed` (по умолчанию `12346`): континенты/провинции, горы, плато, долины, эрозионные прокси, пещеры, V-образные овраги; высоты −9…+88 м.
- Чанки 32×32×32 ячейки (1 м), сетка сэмплов 35³ с ghost-слоем, фоновая генерация/мешинг в `FAsyncTask`, LOD 1/2/4/8 (High: LOD0 в радиусе 6 чанков), полная поддержка LWC.
- **Общая маска земли `ExoTurfField`** (`WorldGen/ExoTurfField.h`): детерминированная функция (Seed, позиция, склон, материал) → `{Green, Dry, Clump}`. Мешер пишет `UV1 = (Green, Dry)` на поверхностные вершины (только Soil/Sand, с учётом склона/высоты); генератор растительности использует ту же `Green` для плотности травы/кустов; спавн ищет зелёный луг (`FindSpawnPoint` учитывает `Meadow`).
- **Спавн**: seed 12346 — зелёная поляна у смешанного леса (`turf green 0.98`) сразу с густой травой; прайм-чанки 3×3 вокруг спавна строят растительность вместе с террейном.

### Воксельный движок
- `int16` SDF (256 ед/м, положительный = воздух) + `uint8` material; копание — монотонное вычитание SDF с обновлением ghost-слоёв соседей.
- Surface Nets + QEF, нормали из градиента, AO, микро-вариация, секции по 10 материалам, `UExoChunkMeshComponent` (PMC) с единой complex-коллизией; Nanite для воксельного мира не используется (runtime-деформация), но **Nanite включён для статичных мешей растительности** (Frostscape Hemlock, импортированные процедурные лиственные).

### Геология и руды
- 10 материалов (+ Air): `soil, sand, stone, iron, copper, gold, silver, uranium, cobalt, philonite`; плотность/твёрдость/время добычи/PBR/геология; `UExoMaterialDataAsset`-оверрайды.
- Стратиграфия (почва, песок в сухих низменностях, камень), 24-метровые рудные prospect-ячейки, формы Pod/Vein/Disseminated/CrystalGeode; все 7 руд находятся в самотесте.

### Копание, физика, обвалы
- 4 инструмента (сфера/капсула/конус), прогресс по материалу, серверная валидация радиуса/частоты/дистанции.
- Локальная устойчивость (`FExoStabilitySolver`: связность + пролёт свода) → collapse-операции; `AExoDebrisField` — пул Chaos-фрагментов; **копание подталкивает растительность**: `UVegetationSubsystem::OnTerrainEditedAuthoritative` проверяет 9 точек опоры дерева (центр + 8 по радиусу ~2.2×ствола) и 5 точек куста; ≤ 4 опор → падение с причиной `SupportLost`, ≤ 6 → событие `Unstable`.

### Растительность (Stage 2 + 2.5)
- **13 видов** (`EVegetationSpecies`): 6 деревьев (spruce, fir, pine, birch, oak, beech), 4 кустарника (shrub_low/thicket/tall/broad), 3 травы (meadow/tall/dry); таблица HP/прочности/высоты/радиуса/вариантов/sway/flutter/веса плотности (`ExoVegetationSpecies.cpp`).
- **Детерминированная генерация** в том же фоновом чанк-джобе после копания: быстрый отсев по колонкам SDF → климат на решётке 4 м → биомы (`ClassifyBiome`: Alpine/DryScrub/Rocky/Conifer/Mixed/Deciduous/Woodland/Shrubland/Grassland) → сетки 6 м (деревья), 3 м (кусты), **50 см (трава)** → привязка к верхней поверхности SDF, уклон, материал, зазоры, spacing/clearance → 64-битные ID (`ExoVegetationId::MakeId`, координаты ячеек замаскированы 21 битом + bias).
- **Плотность по зелени**: `GrassAccept = BiomeFactor × TurfResponse(Green, Dry) × ClumpFactor(Clump, Fine, Tuft) × Density`; на зелёной земле (`Green→1`) — плотный покров, на голом коричневом грунте (`Green→0`) — 0–3%; клочковатость на трёх масштабах, смешивание видов (lush → meadow + tall в кочках; сухо/песок → dry), разброс масштаба 0.80–1.45 и `ColorVariation`. Кусты концентрируются на экотонах зелень/грунт. После Stage 3.1 (наши процедурные пучки травы + густая текстура земли): LUSH Grassland ~2300–2400/чанк (проекция, max ≤ 3000–3800), LUSH Woodland 1255–2101, лесные ядра ~250–330, голый грунт ~10–35; самотест-выборка 16 429 пучков на 50 чанков; 2.4 мс/чанк на генерацию. Шкала `ExoVegDensity` 0..1 — строгое подмножество.
- **Визуал**: один `AExoVegetationWorldActor` с HISM-компонентами по видам/вариантам/LOD (36–45 компонентов), cull-дистанции (High: деревья 95/220 м, кусты 42/110 м, трава 19/55 м; Medium/Low/Ultra — пресеты), ноль акторов на травинку/лист, без физических тел.
- **Frostscape** (`Content/Frostscape` read-only): хвойные `SM_Hemlock_A..F` (Nanite, родные материалы), кусты `SM_Fern_A..D` / `SM_Bush_A..D`; **родной Pivot Painter 2.0-ветер отключён** (дёргался слишком быстро, включая ствол): WPO выключен на компонентах (`SetEvaluateWorldPositionOffset(false)`), `MPC_GlobalWind.Wind Strength = 0`; хвойные/папоротники/кусты статичны. `SM_Grass_A/B` остаются fallback'ом.
- **Трава**: процедурные пучки 42–104 см (86–173 тр., 2 варианта + low) с `M_ExoGrass` — спокойная бегущая волна 0.127 Гц + мягкий флаттер ≤0.57 Гц + приминание игроком; **ветер считается только вблизи: 11→34 м** (дальше WPO=0).
- **Процедурные лиственные** (`birch/oak/beech`): густые кроны 16–24 тыс. тр. (3D-розетки листьев, наружные нормали), **Nanite** (починен флаг `used_with_nanite` — ранее Nanite-деревья рендерились дефолтным материалом), объёмный дальний LOD 2.4–2.8 тыс. тр. (пуфы из 6 развёрнутых карточек); спокойный ветер: волны 0.09–0.15 Гц + флаттер ≤0.8 Гц, амплитуда плавная от силы/порывов, WPO затухает к 0 на 40→100 м; лёгкий наклон ствола 1.6–2.4 см (порыв 3.7–6.4 см). Процедурные хвойные остаются fallback'ом.
- **Ветер**: `UExoWindSubsystem` (20 Гц, детерминированная функция Seed/Time: направление, сила 0.22–0.55, порывы 4–9 с) → `MPC_ExoWind` (`WindDir, WindStrength, Gust, WindTime, PlayerPos, PlayerPushRadius, PlayerPushStrength`) для наших материалов (лиственные, трава, кора, рубка/листва); `MPC_GlobalWind` Frostscape обнулён по силе (ветер пака отключён), `MPC_Season.WinterAmount=0`. Консоль `ExoWind`.
- **Рубка топором**: режим AXE по умолчанию (R переключает), урон 25 за удар (у видов разный HP: birch 63, beech 147 и т.д.), 4 стадии повреждения, V-образная выемка на стволе — заглублённый срез заподлицо с корой: светлая верхняя кромка свежей древесины, тёмная полость/сердцевина, тёмный обод коры, прогрессия по стадиям, несколько выемок при ударах в разные места, щепки (пул ISM), звуки; кусты удаляются. Тоpец-срез (кольца, радиальные трещины, тёмный обод) виден на поваленном дереве. Сервер валидирует дистанцию (≤480 см), частоту (0.12 с), урон (1..60) и вид цели; клиент шлёт `Server_RequestAxeHit`.
- **Падение**: `AExoTreeActor` — непрерывный наклон вокруг основания: `Q=Slerp(Q0,QRest, u^2.15)`, позиция `lerp(Base,Rest,w) − Up·DigIn·sin²(πu)` (основание слегка «вкапывается» в грунт в середине падения), rest-поза вычисляется тем же детерминированным резолвером `ComputeFelledRestTransform` по 12 станциям рельефа (ствол лежит на/чуть в поверхности, без пенетрации бугров, без рывка: поза при u→1 равна финальной). События `Damage/Fell/Settled/ShrubRemoved/Unstable`; `Settled` несёт финальную трансформацию; сервер и клиент считают её одинаково.
- **HUD**: режим/цель/HP/стадии, статистика растительности (`Veg trees … | shrubs … | grass … inst | HISM … | density`), ветер, сеть; debug view 8 — стволы, центр масс, круг опоры, стрелки падения, подписи.

### Земля, материалы и рендер (Stage 2.5)
- **`M_ExoMaster`**: PBR-слои 10 материалов + смешивание 4K-газона `PebblesStonePack T_Grass_4K` (Albedo/Normal/Roughness/AO; линейные копии R/AO в `/Game/Textures/turf/`, fallback — Frostscape `T_GroundGrass` → ambientCG `T_Turf`) по `UV1.x` (green) и сухой соломы по `UV1.y`; **мокрая земля по `UV2=(Wetness, Submersion)`** из мешера: плавная маска `smoothstep(0.15,0.85)`, потемнение `WetDarkening 0.62`, лёгкая десатурация, шероховатость `× lerp(1,0.85,Wet)` с полом `WetMinRoughness 0.45` (без зеркального пересвета); world-space parallax по height-картам (`T_*_D`, до 7–9 см), cavity/roughness/AO от высоты, макро-вариация (±16% альбедо / ±0.10 шероховатости), усиленные нормали. **Оптимизация**: статические свитчи `UseTurf/UseTriplanarBase/UseHeight/UseBaseAO/UseMetalTex` — turf/soil **351 PS-инструкция / 8 сэмплов**, stone 346/12, металлы 317/12, руды 310/9.
- **Материалы растительности**: `M_ExoTreeBark` (detail-normal, height-cavity, per-instance/world вариация, WPO sway), `M_ExoTreeFoliage` и `M_ExoGrass` — **Two-Sided Foliage** с subsurface-подсветкой, AO-ослабленной трансмиссией, top-light boost, per-instance/мировой вариацией оттенка, AO от корня к кончику; травы/листья с наружными нормалями для объёмного света. Компиляция 0 ошибок.
- **Свет и пост-обработка** (`ExoWorldEnvironment` + `DefaultEngine.ini`, подробно — [RENDERING_QUALITY.md](RENDERING_QUALITY.md)): солнце −32° с тёплым оттенком и более длинными тенями, SkyLight 1.3 с «мшистым» нижним полушарием, Lumen GI/отражения (SPG downsample 32, radiance probe 16, половинные отражения), VSM (bias 0, SMRT 4×2, non-Nanite coarse off), туман менее плотный (0.0026, Mie 0.0025, cutoff 180 м), экспозиция −0.5 EV, AO 0.85 + Lumen AO 1.0, контраст 1.10, насыщенность 1.04, bloom 0.15, виньетка 0.12, film grain 0, резкость (Sharpen) 0.80, сплит-тон cool shadows / warm highlights.
- **Чёткость**: `r.ScreenPercentage=100` (manual, dynamic-res off → нативное 1280×720 без апскейла), TSR с history 100% и sharpen 0.80 (сравнивались TAA/FXAA/TSR), отключены хроматическая аберрация, lens flare, motion blur, DoF. `LogRenderState()` при старте логирует viewport/режим разрешения/ключевые cvars.
- **Производительность** (1280×720, RTX 2070 SUPER): **65–71 FPS** на спавне и 60–68 FPS в лесу (было 40–48), кадр 15.4 мс (GPU 14.9 мс). Устранено VSM-предупреждение «Non-Nanite Marking Job Queue overflow» на 1280×720. Узкие места и рычаги — в [STAGE_2_PERFORMANCE.md](STAGE_2_PERFORMANCE.md)/[RENDERING_QUALITY.md](RENDERING_QUALITY.md).

### Вода — ExoWorld Water Engine (Stage 3)
- **Гидрология (`ExoHydrology`, детерминированная по Seed)**: тайлы 256 м (сетка 8 м + padding 160 м): Priority-Flood + ε → плоские котловины-озёра; D8 flow accumulation → ручьи (1.4–2.7 м, 20–45 см) и реки (2.7–6.2 м, 45–115 см); водопады (перепад ≥150 см и уклон ≥0.45); сглаженные кубические осевые линии, U-образное русло, берега ~22°, дно Sand/Soil/Stone по глубине; `RegionId`, `FlowDir`, `FlowSpeed`, `SurfaceZ/BedZ`. Кэш тайлов + LRU высот; **русла/котловины врезаются в SDF** (`CarveSdfCm` в `GenerateChunk`/`SampleField`: воздух над дном, твердь под дном, берег выше воды, песок на дне, почва на берегу; сухие чанки не платят). Спавн избегает воды и мокрых берегов. В 5×5 чанках у спавна (seed 12346) 453 водных ячейки (1.77%: ручьи/реки), в 2 км — 10 озёр (до 7.1 м глубиной, r до 52 м).
- **Симуляция (`UExoWaterSubsystem`)**: разреженные 3D-ячейки 1 м (объём до 1 000 000 см³), активные колонки 32×32 м вокруг фокуса (радиус 2 → 25 колонок, ~281 тыс. ячеек-кандидатов, ~31 МБ; активация по 1 колонке/тик), консервативный парный поток по 6 соседям по разнице свободных напоров (`H = 100·Z + V/Area`, `β=Relaxation·Rate·dt`; горизонталь β≈0.19, вертикаль 0.39, dead-band 0.05 см, CapFrac 0.5/1.0, скорости сглаживаются и ограничиваются), **спящие регионы** (6 шагов < 10 см³ → сон), фиксированный шаг 0.1 с (до 2 шагов/тик, бюджет 3 мс). Граница активной зоны — резервуары по baseline-гидрологии (вода ручья/озера втекает в выкопанную рядом яму и уходит в канал). **Журнал массы**: `Initial + Inflow − Outflow − Current`, ошибка ~0 (HUD `err 0.0000 m³`). **Водопады**: вертикальный перенос + флаг `bWaterfall`; **тоннели/пещеры**: 3D-ячейки заполняются сверху вниз/по напору. Отладка: `ExoWaterFill/Drain/Dam/Undam/Gravity/Speed/Force/Probe/Mass`, `SetSimSettings`, `ForceSimulateSteps`.
- **Взаимодействие с рельефом**: `ExoChunkSubsystem` вызывает `Water->OnChunkReady/OnChunkUnloading` и `OnTerrainEdited(Authoritative)` для копания/обвалов/удалённых правок; вода перечитывает твёрдость ячеек и переливается в новые полости. **Дамбы/барьеры**: `AddBarrier/RemoveBarrier` (команды `ExoWaterDam/Undam`, радиус в точке прицела; API для будущих строительных блоков) — вода задерживается, уровень перед дамбой растёт, переливается через край, после снятия поток восстанавливается. Мокрая земля/камни: `UV2=(Wetness, Submersion)` в мешере (baseline-гидрология; обновляется при ремеше).
- **Рендер (`AExoWaterWorldActor` + `M_ExoWater`)**: поверхность строится из ячеек симмуляции по 32-м чанкам (сетка 35×35 + запас 2 ячейки, сглаживание 3×3, бесшовные границы), секции Lake/River/Waterfall, вертикальные полотна только для ячеек с флагом `bWaterfall` (высота ≤4.5 м). Материал: Translucent + преломление IoR 1.33, DepthFade, двухслойные flow-map нормали, Fresnel-отражения/Lumen/SSR, поглощение по глубине (бирюза→тёмный сине-зелёный), пена у берега и на быстринах (>40 см/с), мягкие блики (Specular 0.32, Roughness 0.115–0.22), без mirror-пересвета. Процедурные CC0-текстуры (`SourceArt/Water`: нормали A/B, пена, детали). `ExoWaterQuality 0..3` / `Exo.Water.Quality`, `Exo.Water.RenderRadius`. 4–6 активных чанков, 1–5 тыс. тр., перестройка dirty-чанка 0.5–1.7 мс, стоимость воды ~0.3–0.7 мс GPU (2–5 FPS).
- **Туман у воды (`AExoWaterAtmosphere` + `BP_FogArea` из `Content/FogArea`)**: 1 Гц, пул 6 слотов: над озёрами (радиус ≥7 м, сфера 1 м масштабируется `r·0.85/50`, центр на поверхности +70 см, плавное появление/затухание, плотность 0.75, холодный оттенок (0.05,0.068,0.08) / (0.88,0.94,1.0)) и над водопадами; компоненты BP переводятся в Movable; `Exo.Water.Mist 0/1`, `ExoWaterAtmosphereStats`.
- **Подводный вид (`ExoWorldEnvironment`)**: при погружении камеры (`QueryWaterAt` → `Submersion > 0`) плавно за 0.25 с: тифт (0.55,0.85,0.80), насыщенность ×0.72, контраст ×0.86, виньетка 0.48, туман 0.35–1.25/м (видимость ~70% на 20 м у поверхности, ~52% на 10 м при глубине 6 м), SkyLight ×0.35; при всплытии точное восстановление базовых значений (лог `camera UNDERWATER` / `overrides restored`).
- **Физика (`ExoWaterPhysics`)**: плотности (дерево 600, кора/сруб 620, песок 1500, почва 1600, камень 2600, металлы/руды), `ComputeBuoyancyAndDrag` (выталкивание по погружённому объёму, вес, квадратичное+линейное сопротивление относительно скорости воды, угловое сопротивление, COM-момент); `UExoWaterBuoyancyComponent` для будущих построек; Chaos-фрагменты `AExoDebrisField` плавают/тонут/сносятся течением, `SpawnWaterProbe(Location, DensityKgM3, SizeCm)` (команда `ExoWaterProbe`); персонаж: **Wading** (замедление до ×0.45 на глубине ~1 м, снос течением, прыжок запрещён глубже 55 см), **Swimming** (глубина >1.05 м: MOVE_Flying с ручным управлением, W по направлению камеры, Sprint 390 см/с, Space вверх +200 см/с, Ctrl/C вниз −200 см/с, линия плавучести ~61% капсулы под водой, лёгкий боб камеры), выход на отлогий берег/подводную ступень, наземное управление не изменено; геттеры `IsInWater/IsSwimming/IsWading/IsUnderwaterCamera/...`.
- **Вода и растительность**: `UVegetationSubsystem::TickFloodUpdate` (каждые 0.25 с, до 400 растений/2 мокрых чанка + 64 сухих пробы): трава скрывается при воде >15 см над основанием, кусты >25 см; при отходе воды визуалы возвращаются; деревья пишут `FloodDepthCm` (без гибели; хук на будущее). Самотест/лог: затопление проверяется в игре у ручья/озера.
- **HUD/отладка**: строка `Water cells N (M active, K regions) | barriers | mass m³ | err m³ | sim ms`; `ExoDebugView 9` — поверхность/ячейки по типам и глубине, стрелки скоростей, барьеры, границы активных регионов, легенда.

### Сохранение и сеть
- **`FExoWorldPersistence` v5**: `world.exom` (манифест 44 байта: версия v5 + `SavedVegChunkCount` + `SavedWaterChunkCount`), `c_x_y_z.exod` (терраин, формат v3 не изменён), `v_x_y_z.exov` (события растительности), **`w_x_y_z.exow`** (водные дельты: 24-байтный заголовок + 20-байтные записи ячеек (абсолютный объём) и барьеров; magic «EWOW»; проверка координат/конечности/дублей; пустая дельта удаляет файл); чтение v1–v4 и автоапгрейд манифеста; сброс слота удаляет `w_*.exow`. Вода сохраняет только дельты относительно baseline-гидрологии; после рестарта дельты применяются (`RebuildDeltasFromPersistence`), журнал воды пересобирается из сохранённых дельт (sequence 1..N).
- **Сеть воды**: отдельный журнал `FExoWaterEvent` с `WaterSequence`, `FExoWaterBatcher` (≤16 событий / ≤1100 байт, 24 байта заголовка), RPC `Server_RequestWaterSync`, `Client_ReceiveWaterEventBatch`, `Client_ReceiveWaterSyncInfo`; синк запускается после завершения растительного синка; клиент принимает только события с `Sequence > LastReceivedWaterSequence`, применяет `ApplyConfirmedEvent(s)` (дельты ячеек/барьеры/сброс региона); flush 20 Гц, ≤3 батча/игрока/флаш; журнал ≤50 000 событий с обрезкой; геометрия воды не передаётся.
- **Сеть растительности**: отдельный журнал `FExoVegEvent` с монотонной `VegSequence`, `FExoVegBatcher` (≤12 событий / ≤1100 байт), RPC `Server_RequestAxeHit`, `Server_RequestVegSync`, `Client_ReceiveVegEventBatch`, `Client_ReceiveVegSyncInfo`; клиент применяет только события с `Sequence > LastReceivedVegSequence`, late join получает бэклог; терраин-протокол Stage 1 не изменён. см. [VEGETATION_NETWORKING.md](VEGETATION_NETWORKING.md), [WATER_NETWORKING.md](WATER_NETWORKING.md), [WATER_PERSISTENCE.md](WATER_PERSISTENCE.md).

## Проверка (фактические результаты)

| Проверка | Результат |
|---|---|
| Сборка `ExoWorldEditor Win64 Development` | Успешно (финальная сборка после всех правок Stage 3) |
| Сборка `ExoWorld Win64 Development` (Game) | Успешно; **упакованный standalone** — см. `Scripts/package.ps1` (BuildCookRun) и таблицу ниже |
| Headless `ExoSelfTest` | **72/72**, exit 0 (50 чанков: 182 дерева, 161 куст, 16 429 травы; 5.5–6.1 мс/чанк с террейном; 9 проверок гидрологии: 453 водных ячейки = 1.77% в 5×5 чанках у спавна, 10 озёр в 2 км, врезка русла: воздух +22.2 см над дном, твердь −46.9 см под дном, дно Sand, берег Soil, швы идентичны) |
| Импорт растительности | `import_vegetation_assets.py`: 0 ошибок/предупреждений, 40 мешей, 24 MI, 55 текстур, 15 звуков; `M_ExoTreeBark/Foliage` — `used_with_nanite`, `always_evaluate_world_position_offset`; манифест 39 записей / 31 уникальный меш (21 Frostscape-нативных без WPO, 18 импортированных: 9 лиственных Nanite + 9 процедурных трав); `verify`: PASS, 0 warnings |
| Импорт материалов земли/воды | `import_assets.py`: 0 ошибок, `M_ExoMaster` (351 PS / 8 сэмплов turf/soil; turf — `PebblesStonePack T_Grass_4K`; wetness по UV2 с полом шероховатости 0.45); `build_water_assets.py`: `M_ExoWater` 1562 PS / 8 сэмплов, 0 ошибок |
| Гидрология | `HYDROLOGY.md`: 1.77% водных ячеек (ручьи/реки) у спавна, 10 озёр в 2 км (до 7.1 м), тайл 2.2–3.7 мс, `GenerateChunk` реки 3.57 мс; 0 нарушений свободного борта/подъёма вверх по склону |
| Симуляция (harness, 0 ошибок) | Яма у ручья: 27/27 ячеек заполнены, Error 0.0; дамба: уровень 50 см → после снятия 25 см, Error 0.0; канал: ≥98% расхода, Error 0.0; пещера: 1 м³ падает на 3 ячейки, водопад-флаг, Error 0.0; бассейн 5×5: сон за 56 шагов, дрожание 0.012 см/шаг; gravity/barrier/drain: Error ~1e-10; 0.1 мс/шаг в движке (25 колонок) |
| Standalone запуск (seed 12346, 1280×720) | Спавн — густой зелёный луг у леса: 592 дерева, 805 кустов, 110 918 инст. травы (HISM 39 / 241 220), **72 FPS**; HUD `Water cells 819 (281 600 active, 25 regions) | mass 129.6 m³ | err 0.0000 m³`; озеро/река — **75–89 FPS**, вода+туман стоят 2–5 FPS |
| Вода (визуал/сценарии) | `water_lake_final.png`, `water_lake_mist_final.png` (гладкая бирюзовая поверхность, пена у берега, мягкий туман `BP_FogArea`), `water_river_stream.png` (чистый ручей в сглаженной песчаной ложбине), `water_underwater.png`/`water_underwater_restored.png` (подводный пост-процесс + восстановление); NaN-пересвет и «стеклянные стены» исправлены |
| Физика | 30/30 оффлайн-проверок (равновесное погружение = плотность/1000, камень 603 см/с² vs 980, терминальная скорость 273 см/с); персонаж: Wading/Swimming/Dive, выход на берег; наземное управление не изменено |
| Сохранение/перезагрузка | v5: `w_*.exow` (автосейв, дельты + барьеры), повторный запуск: `Restored 6 saved delta chunk(s) (1521 cell record(s))`, вода/барьеры восстанавливаются; v1–v4 читаются и апгрейдятся; растительность v4 (`v_*.exov`, 7 событий) по-прежнему восстанавливается |
| Сеть | Stage 1: dedicated `-server -nullrhi` + клиент по IP, live-копание и late join проверены; Stage 2/3: журналы `VegEventLog`/`WaterEventLog`, батчеры, RPC, синк и восстановление журнала из дельт реализованы и собираются; живой многоклиентский тест воды/растительности — см. ограничения |
| Ветер/анимация | Хвойные (Frostscape Hemlock) и папоротники/кусты статичны (PP2 WPO отключён); лиственные Nanite (наш материал) — плавные волны 0.09–0.15 Гц + флаттер ≤0.8 Гц, WPO 40→100 м; трава — 0.127 Гц + ≤0.57 Гц, WPO 11→34 м; в окне: зона хвойных diff 1.56 (TSR-шум), крона 0.8–4.9, трава 2.9–12.5 |

Скриншоты: `Docs/Screenshots/01..05_*` (Stage 1), `06_meadow_spawn_stage25.png`, `07_tree_chop_gash.png`, `08_tree_falling.png`, `09_tree_felled.png` (Stage 2.5), `10_spawn_meadow_stage3.png`, `water_lake_final.png`, `water_lake_mist_final.png`, `water_lake_surface.png`, `water_river_stream.png`, `water_underwater.png` (Stage 3).

## Ограничения (честно)

- **Вода — модель**: ячеистая консервативная модель без инерции/уклона (наклонные русла стремятся к плёсам; скорости течения задаются baseline-гидрологией и сглаженным полем скоростей); сетка 1 м квантует береговую линию (сглаживается мешем и DepthFade); замкнутая полость, питаемая только снизу, не поднимается выше входа; региональные котловины глубже 6.5 м не превращаются в озёра; воксельная граница песок/почва вблизи может ступенчато читаться; «настоящие» водопады с большим перепадом данных есть, но крупный водопад не проверен вплотную (вблизи спавна водопадов нет); естественная подводная съёмка требует глубины >1.5 м (проверено отладочным хук-путём).
- **Дамбы из грунта**: рельеф в Stage 1–3 только вычитается; дамбы реализованы как водные барьеры (`ExoWaterDam/Undam`, API `AddBarrier/RemoveBarrier` для будущего строительства Stage 4); после снятия барьера поток восстанавливается.
- **Мокрая земля**: UV2 wetness статичен на меше (baseline-гидрология), обновляется при ремеше чанка (копание/смена LOD); живая линия воды обрабатывается DepthFade/пеной.
- **Растительность/ветер**: хвойные, папоротники и кусты Frostscape статичны (родной Pivot Painter 2.0 дёргался слишком быстро и вращал стволы целиком; пак read-only — WPO отключён на компонентах, `MPC_GlobalWind.Wind Strength=0`); трава — наши процедурные пучки (42–104 см), визуально чуть более «травинчатые», чем скан-пучки Frostscape; `SM_Grass_A/B` остаются fallback'ом; `ColorVariation` травы пока не передаётся в HISM custom data.
- **Frostscape**: лиственные породы в паке отсутствуют (только хвойный Western Hemlock лес) — берёза/дуб/бук процедурные; снег отключён (`WinterAmount=0`); `SM_Hemlock_B` имеет часть геометрии ниже пивота; пак платный, его файлы нельзя распространять отдельно от лицензии (в публичный git не входит).
- **Тени/свет**: VSM-предупреждение о non-Nanite marking queue может появляться в разрешениях >1080p; Lumen GI — главный потребитель GPU (~3.7 мс); planar-проекция soil/sand может тянуться на вертикальных грунтовых стенах.
- **Сеть**: живые многоклиентские тесты рубки/late join для растительности и воды в этом раунде не проводились (протоколы, батчеры, RPC, синк, восстановление журнала из дельт собраны; самотест батчинга/релевантности проходит, headless-смоук симуляции/сохранения выполнен). Рекомендуется отдельный прогон dedicated-сервер + 2 клиента (сценарии в `WATER_NETWORKING.md`).
- **Геймплей**: распил брёвен (`LogCreated`), дроп ресурсов (`TreeDestroyed`), инвентарь, крафт, строительство, насосы/шлюзы/резервуары, осадки/испарение/замерзание/загрязнение — не реализованы (API/хуки зарезервированы).
- **Ассеты**: Fab-модели (Quixel) не скачивались — используются паки пользователя (Frostscape, FogArea, PebblesStonePack), Poly Haven/ambientCG (CC0), процедурные текстуры/glTF и синтезированные звуки. В публичном git-репозитории паки пользователя исключены (`.gitignore`), для сборки нужны локально.
- **Упаковка**: `.exe` собирается `Scripts/package.ps1` (BuildCookRun, Development) в `Packaging\`; папка `Packaging/` и бинарники в git не входят. `ExoWorldServer` target не собирается бинарной поставкой UE 5.9.
- **Старые ограничения Stage 1**: LOD1+ террейна с юбками/экстраполяцией (в High виден только LOD0), фрагменты — fallback-сферы, обвалы — локальная модель (связность + пролёт свода).

## Документация

- [ARCHITECTURE.md](ARCHITECTURE.md) — архитектура, контракты, потоки данных (Stage 1–3).
- [STAGE_3_AUDIT.md](STAGE_3_AUDIT.md), [WATER_ARCHITECTURE.md](WATER_ARCHITECTURE.md) — аудит и архитектура ExoWorld Water Engine.
- [WATER_SIMULATION.md](WATER_SIMULATION.md), [HYDROLOGY.md](HYDROLOGY.md), [RIVERS_AND_LAKES.md](RIVERS_AND_LAKES.md), [WATER_RENDERING.md](WATER_RENDERING.md), [WATER_TERRAIN_INTERACTION.md](WATER_TERRAIN_INTERACTION.md), [WATER_PHYSICS.md](WATER_PHYSICS.md), [WATER_PERSISTENCE.md](WATER_PERSISTENCE.md), [WATER_NETWORKING.md](WATER_NETWORKING.md), [STAGE_3_PERFORMANCE.md](STAGE_3_PERFORMANCE.md), [STAGE_3_ASSET_SOURCES.md](STAGE_3_ASSET_SOURCES.md) — вода во всех деталях.
- [STAGE_2_AUDIT.md](STAGE_2_AUDIT.md), [STAGE_2_5_PLAN.md](STAGE_2_5_PLAN.md) — аудит Stage 1 и планы/распределение работ Stage 2 / 2.5.
- [VEGETATION_ARCHITECTURE.md](VEGETATION_ARCHITECTURE.md), [TREES.md](TREES.md), [TREE_CUTTING.md](TREE_CUTTING.md), [WIND_ANIMATION.md](WIND_ANIMATION.md), [GRASS_AND_SHRUBS.md](GRASS_AND_SHRUBS.md), [VEGETATION_DENSITY.md](VEGETATION_DENSITY.md), [GROUND_AND_VOLUME.md](GROUND_AND_VOLUME.md) — растительность, плотность/экология/затопление, деревья, рубка/падение, ветер, земля/шейдер/влажность.
- [VEGETATION_PERSISTENCE.md](VEGETATION_PERSISTENCE.md), [VEGETATION_NETWORKING.md](VEGETATION_NETWORKING.md), [NETWORKING.md](NETWORKING.md) — сохранение и сеть (рельеф/растительность/вода).
- [RENDERING_QUALITY.md](RENDERING_QUALITY.md), [STAGE_2_PERFORMANCE.md](STAGE_2_PERFORMANCE.md), [Docs/STAGE2_GRAPHICS.md](Docs/STAGE2_GRAPHICS.md) — рендер/чёткость/свет, производительность, материалы растительности.
- [STAGE_2_ASSET_SOURCES.md](STAGE_2_ASSET_SOURCES.md), [STAGE_3_ASSET_SOURCES.md](STAGE_3_ASSET_SOURCES.md), [ASSET_SOURCES.md](ASSET_SOURCES.md) — источники и лицензии ассетов.
- [WORLD_GENERATION.md](WORLD_GENERATION.md), [VOXEL_ENGINE.md](VOXEL_ENGINE.md), [GEOLOGY.md](GEOLOGY.md), [PHYSICS.md](PHYSICS.md), [ROADMAP.md](ROADMAP.md) — Stage 1, планы и дорожная карта.
- [Docs/GRAPHICS.md](Docs/GRAPHICS.md), [Docs/notes_*](Docs/) — детальные заметки агентов-разработчиков Stage 1.

## Структура репозитория

```
Config/                 DefaultEngine/Game/Input.ini (рендер-настройки Stage 2.5, вода/сеть)
Content/                импортированные текстуры/материалы/меши/звуки/карта (кроме платных паков — они в .gitignore)
Content/Frostscape/     платный пак пользователя (read-only; локально, не в git)
Content/FogArea/        пак тумана пользователя (локально, не в git)
Content/PebblesStonePack/ пак мокрого травяного грунта пользователя (локально, не в git)
Content/Water/          M_ExoWater + MI_Water_* + процедурные текстуры воды (CC0, в git)
Content/Vegetation/     render_manifest.json, MPC_ExoWind
Source/ExoWorld/        C++ модуль: Core, WorldGen (+ExoTurfField), Geology, Voxel, World,
                        Mining, Physics, Character, Gameplay, Rendering, Networking,
                        Persistence, Vegetation, Water, Tests
SourceArt/              Water/ (CC0-текстуры воды); Vegetation/Generated + манифесты; Textures/ и Raw/ — качаются скриптами (в .gitignore)
Scripts/                import_assets.py, fetch_sourceart.py, verify_assets.py, build.ps1, package.ps1,
                        run_game.ps1, run_server.ps1, game_input.py, capture_window.py
Scripts/vegetation/     fetch/prepare/gen/import/verify/synthesize + run_ue_python.ps1
Scripts/water/          gen_water_textures.py, build_water_assets.py, run_water_assets.ps1, inspect_fogarea*.py
Tools/WaterHarness/     оффлайн-harness симуляции воды (ExoWaterSimCore.h)
Docs/                   заметки, STAGE2_GRAPHICS.md, скриншоты
```

## Лицензии ассетов

- **Frostscape** (CropCraft Studios, Fab), **FogArea**, **PebblesStonePack** — паки, добавленные пользователем; используются внутри проекта по их лицензиям, файлы паков не перераспространяются и исключены из публичного git (`.gitignore`).
- **Poly Haven / ambientCG** — CC0 1.0 (фолбэки, текстуры коры/листвы/почвы/камня/металлов, `Grass001`), списки и ссылки — в [STAGE_2_ASSET_SOURCES.md](STAGE_2_ASSET_SOURCES.md), [STAGE_3_ASSET_SOURCES.md](STAGE_3_ASSET_SOURCES.md), [ASSET_SOURCES.md](ASSET_SOURCES.md).
- **Процедурные ассеты** (`gen_vegetation_meshes.py`, `gen_water_textures.py`, `synthesize_vegetation_audio.py`) — оригинальные, CC0.
- Код проекта — учебный/прототип Stage 3. Репозиторий: https://github.com/BAZESHOT1/ExoWorld (BSD-3-Clause `LICENSE`).
