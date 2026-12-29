# Stage 5.7 → 0.10.3 — глубокая оптимизация графики и производительности (сводка интегратора)

Версия **0.10.3** (`Config/DefaultGame.ini`, `SExoMainMenu.cpp` — `v0.10.3`). Цель — убрать перегрузку GPU/CPU на обычных ПК без потери качества картинки, механик и физики: облака/небо, растительность, вода, чанки/дальний террейн, пресеты качества и настройки. Плюс исправление ориентации и поворота колёс/гусениц (запрос пользователя). Подробности по каждому блоку — в документах агентов:
[STAGE_5_7_OPT_RENDER.md](STAGE_5_7_OPT_RENDER.md), [STAGE_5_7_OPT_VEG.md](STAGE_5_7_OPT_VEG.md), [STAGE_5_7_OPT_WORLD.md](STAGE_5_7_OPT_WORLD.md), [STAGE_5_7_OPT_CONFIG.md](STAGE_5_7_OPT_CONFIG.md), [STAGE_5_6_BUILD_ROTATION_FIX.md](STAGE_5_6_BUILD_ROTATION_FIX.md) (§8 — колёса/гусеницы).

## 1. Базовый профиль (до оптимизации)

Оконный `UnrealEditor.exe -game`, 1920×1080, пресет Medium (со старыми сохранёнными ключами настроек: `r.ViewDistanceScale=1`, `ShadowQuality=3`, TSR, VSM bias 0), RTX 2070 SUPER, сцена — луг у леса (стартовый вид), обычный кадр **14.16 мс (~70 fps)**, GT 3.4–4.3 мс (упор в GPU).

| GPU-пасс (включительно) | мс | Доля |
|---|---|---|
| **VolumetricCloudShadow** (карта теней облаков) | **1.88** | 13 % |
| **CloudSkyAO** (AO неба от облаков) | **1.50** | 11 % |
| VolumetricCloud (view trace) | 0.24 | 2 % |
| PostProcessing / TSR | 3.12 | 22 % |
| RenderDeferredLighting (из них DiffuseIndirectAndAO 1.69: LumenIrradianceFieldGather 1.07, SSR 0.20; Lights 0.53; TranslucencyVolumeLighting 0.26; SSS 0.23) | 2.39 | 17 % |
| ShadowDepths (RenderVirtualShadowMaps(Non-Nanite) 1.77) | 2.00 | 14 % |
| RasterPasses | 1.67 | 12 % |
| **RenderVelocities(Opaque)** (отдельный velocity-пасс WPO-растительности) | **1.41** | 10 % |
| BasePass | 0.88 | 6 % |
| GlobalDistanceField | 0.20 | 1 % |

После поворота камеры в плотную растительность кадр вырастал до ~33–38 мс (GPU-bound, GT 5.8–6.9 мс, RT 0.00) — те же пассы масштабировались в ~2.5 раза (VSM 5.33, RenderDeferredLighting 6.55, RenderVelocities 4.83, RasterPasses 3.77, TranslucencyVolumeLighting 2.51, SSS 1.65). Также зафиксированы CPU-спайки: стартовый кадр до 1240 мс (первичный синк-прайм чанков) и тик дальнего террейна `max=12.45 мс` при `avg=0.653 мс` в установившемся режиме.

Дополнительно выяснилось: на машине в `Saved/Config/WindowsEditor/GameUserSettings.ini` лежали старые индивидуальные ключи (`ViewDistance=1`, `ShadowQuality=3`, `AntiAliasing=3`), которые полностью перекрывали таблицу Medium (0.6 / TAA / VSM bias 2.0 / тени Medium) — то есть «Medium» фактически работал как High по ряду параметров.

## 2. Что сделано

### 2.1. Небо, облака, горный туман, скайлайт (`STAGE_5_7_OPT_RENDER.md`)

- **Облака (`ExoSkyVisuals.cpp`)**: Medium — объёмные облака остаются, но **карта теней облаков и sky AO выключены** (это 3.38 мс из 14.16), трассировка 22→14 км, меньше выборок (view 0.50→0.45, потолок 64 луча, отражения 0.20, ранний выход по пропусканию 0.03). High — карта теней 512 (было 2048) / 48 лучей, sky AO 1024 / 8 выборок, трассировка 24 км, view 0.65. Ultra — без изменений (2048/2048, 45 км, 1.0/0.75). Coverage/density/материал не тронуты — вид облаков сохраняется.
- Исправлены две ошибки прежнего кода: писались несуществующие cvar'ы (`r.VolumetricCloud.ViewRaySampleCountMax`), поэтому ограничения выборок не работали; смена `Exo.Quality` не переприменяла профиль облаков. Теперь все входы (пресет + override-cvar'ы) опрашиваются 2 раза/с и применяются на лету.
- Новые cvar'ы: `Exo.Sky.CloudShadowMap`, `Exo.Sky.CloudSkyAO`, `Exo.Sky.CloudTracingMaxKm`, `Exo.Sky.CloudViewSampleScale`, `Exo.Sky.CloudShadowMapRes` (`-1` = авто по профилю).
- **Горный туман (`ExoMountainFog.cpp`)**: бюджет «клубов» по пресету `Exo.Sky.MountainFog.MaxPuffs` — Low 0, Medium 10, High 16, Ultra 20 (было до 20 на всех); лишние слоты скрываются сразу, кэш скоринга кандидатов, пропуск лишних записей в MID.
- **Скайлайт (`ExoWorldEnvironment.cpp`)**: реже пере-захват неба — `Exo.Sky.CaptureAngleDegrees` 0.9→**2.2°**, `Exo.Sky.CaptureIntervalSeconds` 1.25→**3.0 с**, с адаптацией: золотой час ×0.55 (~1.2°/1.65 с), глубокая ночь ×2 (4.4°/6 с); `Exo.Sky.SkyLightRecapture 0` — только начальный захват (A/B). `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles`: Low/Medium 2, High 3, Ultra 4 (было 4 везде). В `ApplyBaselineLook` повороты светил, плотность тумана и интенсивность скайлайта не пишутся, если изменение ниже порога (0.05°, 0.15 %, 0.0015) — меньше `MarkRenderStateDirty` каждый кадр.
- **Звёздный купол и луна**: днём (fade звёзд = 0) — ранний выход без запросов камеры/трансформов/MID; параметры MID только при квантованном изменении; трансформ купола/луны — только при сдвиге камеры/повороте выше порога.

### 2.2. Растительность, деревья, камни (`STAGE_5_7_OPT_VEG.md`)

- **Тени**: кусты больше не пишутся в VSM-тени (авто: Low/Medium/High — выкл, Ultra — вкл; `Exo.Veg.ShrubShadows`); мелкие камни без теней (`Exo.Rock.Shadows 0`). Тени деревьев сохранены.
- **Lumen/DF/RT**: кусты, трава, опавшие листья/стволы и мелкие камни исключены из Lumen-карт, Distance Fields и ray tracing (`bAffectDistanceFieldLighting/bAffectDynamicIndirectLighting/bVisibleInRayTracing = false`).
- **WPO-ветер**: `WorldPositionOffsetDisableDistance` — ветер считается только вблизи: трава/кусты 17/26/34/42 м (`Exo.Veg.WPO.CullCm`), деревья 60/85/110/130 м (`Exo.Tree.WPO.CullCm`), с ограничением 92 % дистанции отсечения. Для дальних инстансов WPO-граф не исполняется, VSM-страницы с ними кэшируются.
- **Velocity-пасс**: `bWorldPositionOffsetWritesVelocity = false` для травы/кустов/деревьев (`Exo.Veg.WPO.Velocity 0`, `Exo.Tree.WPO.Velocity 0`) — растительность уходит из отдельного `RenderVelocities` (1.41 мс). Если на каком-то пресете заметен «призрак» ветра в TAA/TSR — можно вернуть `1`.
- **Статическая мобильность** HISM травы/кустов и ISM камней; меньше записей в `MPC_ExoWind` (ветер не шлёт параметры, когда заморожен и неизменен; мост Frostscape ≤ 0.5 с / только при изменении).
- **Отсечение**: `Exo.Veg.CullScale`, `Exo.Tree.CullScale` (по умолчанию 1.0 — дальность не менялась; ручка для A/B).
- Аудит `ExoVegetationSubsystem`, `ExoTreeSubsystem`, `ExoLooseRockSubsystem` — лишней пер-кадровой работы нет, изменений не потребовалось.

### 2.3. Вода, дальний террейн, чанки (`STAGE_5_7_OPT_WORLD.md`)

- **Чанки (`ExoChunkSubsystem`)**: `ScheduleJobs()` больше не сканирует все записи и `DesiredChunks` каждый кадр — только по флагу `bScheduleDirty` (выставляется при смене состояния/фокуса/добавлении/удалении/освобождении слота); счётчик `GetRecordsRevision()`.
- **Дальний террейн (`ExoFarTerrainSubsystem`)**: пере-сбор загруженных чанков только при изменении ревизии, пропуск скана 425 тайлов в установившемся режиме, MID-параметры дымки — только при изменении. Холостой тик 0.653 мс → ~0.01–0.03 мс. Спайки перестройки объединённого меша (avg 0.98 / max 3.12 мс) и стартовый прайм оставлены как есть (осознанный синк-прайм).
- **Вода (`ExoWaterRenderer`)**: хэш квантованных входов ячейки (сетка, поверхность 0.5 см, глубина 1 см, скорость 2 см/с, тело, водопад) + маска секций — при совпадении меш не перегенерируется (пропуск foam-губы, двух сглаживаний, под-сетки 67×67, shore-SDF и триангуляции); загрузка в буфер и раньше пропускалась по `GeometryHash`. Новый cvar `Exo.Water.UpdateHz` (`-1` авто: Low 1.6 / Medium 2.8 / High 4.0 / Ultra 6.5 Гц; `0` — прежние интервалы бит-в-бит). Качество (0..3, преломление/отражение/MID) не менялось.

### 2.4. Пресеты качества, сохранённые настройки, конфиг (`STAGE_5_7_OPT_CONFIG.md`)

- Все 4 таблицы пресетов (`ExoQualitySubsystem.cpp`) пересобраны и синхронизированы с `ExoGraphics::DefaultsForPreset` (добавлена headless-проверка совпадения таблиц и дефолтов):

| Cvar | Low | Medium | High | Ultra |
|---|---|---|---|---|
| `r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles` | 2 | 2 | 3 | 4 |
| `r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget` | 50 | **70** (было 100) | 400 | 400 |
| `r.Lumen.IrradianceFieldGather.GridResolution` | 32 | **48** (было 64) | 64 | 64 |
| `r.TranslucencyLightingVolume.Dim` | 32 | **48** (было 64) | 64 | 64 |
| `r.SSS.Quality` / `r.SSS.SampleSet` | 0 / 0 | 0 / **1** (было 2) | 0 / 2 | 1 / 2 |
| `Exo.Sky.CaptureAngleDegrees` / `CaptureIntervalSeconds` | 2.6 / 3.6 | 2.2 / 3.0 | 2.2 / 3.0 | 2.0 / 2.6 |
| `Exo.Veg.ShrubShadows` | 0 | 0 | 0 | 1 |
| `Exo.Veg.WPO.CullCm` / `Exo.Tree.WPO.CullCm` | 1700 / 6000 | 2600 / 8500 | 3400 / 11000 | 4200 / 13000 |
| `Exo.Veg.WPO.Velocity` / `Exo.Tree.WPO.Velocity` / `Exo.Rock.Shadows` | 0 | 0 | 0 | 0 |
| `Exo.Sky.Clouds` / `Exo.Sky.MountainFog` | 0 / 0 | 2 / 1 | 2 / 1 | 2 / 1 |

  Каждый cvar сверен с исходниками UE 5.9 (см. таблицу в `STAGE_5_7_OPT_CONFIG.md` §3); устаревшие имена (`r.TranslucencyLightingVolumeDim`, `r.VolumetricCloud.ViewRaySampleCountMax`) не используются. Профили облаков и число клубов тумана остаются `-1` (авто от пресета), чтобы работали консольные override'ы.
- **Исправлено перекрытие пресета старыми ключами**: новые ключи `[ExoWorld.Settings] GraphicsPresetApplied` (0..3, +4 = «Минимум») и `GraphicsTableVersion=2`. Явная смена пресета (`ExoQuality <Low|Medium|High|Ultra>`, `Exo.Quality`, чип пресета + «Применить» в настройках) перезаписывает индивидуальные ключи дефолтами пресета; несовпадение сохранённого пресета с активным (URL `?Quality=`, `-Quality=`, ini) — тоже; легаси-сейв без `GraphicsPresetApplied` с тем же пресетом сохраняет ключи пользователя и только проставляет метку; правки отдельных ползунков + «Применить» сохраняются и переживают перезапуск. «Минимум (слабый ПК)» и все 23 контрола настроек сохранены.
- `Config/DefaultEngine.ini` `[SystemSettings]` синхронизирован с Medium.
- Мелкие исправления соответствия UI ↔ пресеты: `ShadowBiasForLevel(Medium)` 0.5→2.0 (полуразрешение VSM, как в таблице), Ultra сохраняет bias −0.5 (не перезаписывается на 0), Low без горного тумана.

### 2.5. Колёса и гусеницы: ориентация и поворот (`STAGE_5_6_BUILD_ROTATION_FIX.md` §8)

- Призрак колеса/гусеницы по умолчанию ориентируется по направлению **сиденья пилота** (первый полный `PilotSeat` постройки: +X→0°, +Y→90°, −X→180°, −Y→270°); нет сиденья — 0°.
- Клавиши поворота (`RotateYaw/…`) теперь вращают призрак движителя шагами 90° вокруг центра блока (тангаж/крен для движителей игнорируются); сброс поворота возвращает к ориентации по сиденью.
- Поставленные блоки, анимация колёс (вращение/руль) и вся лента гусеницы (траки, катки, звёздочка, ленивец) и физика гусениц (точки контакта катков вдоль повёрнутой оси) учитывают `Block.LocalRot`.
- Ограничения: коробка занятости повёрнутого движителя остаётся по базовому footprint у клетки крепления (как у остальных мультиблоков); поворот квантуется на 90°; перенос сиденья после установки движителей не переориентирует их.

## 3. Ожидаемый эффект (Medium, 1080p)

| Источник | Оценка экономии GPU |
|---|---|
| Облака: выкл. cloud shadow map + sky AO, трассировка 14 км | ≈ **3.4–3.6 мс** (1.88 + 1.50 + ~0.05–0.15) |
| TAA вместо TSR на реальном Medium (если раньше перекрывали старые ключи) | ≈ **2.4 мс** |
| Растительность: уход из velocity-пасса, кусты/камни без VSM-теней, WPO только вблизи | ≈ **0.7–1.7 мс** (velocity 0.5–1.1 + тени 0.2–0.6 + base pass 0.05–0.2) |
| Lumen IFG budget 100→70 / grid 64→48 | ≈ 0.15–0.35 мс |
| Translucency Lighting Volume 64³→48³ | ≈ 0.05–0.15 мс (в плотной сцене до ~1–2 мс) |
| SSS SampleSet 2→1 | до ≈ 0.3–0.5 мс, когда кожа персонажа в кадре |
| Скайлайт-пере-захват реже (3 с / 2.2°, FreezeAfterCycles 2) | меньше периодических хитчей GPU/CPU |
| Туман: 10 клубов вместо 20 на Medium | меньше overdraw прозрачности |
| Холостой тик дальнего террейна | CPU 0.65 → ~0.02 мс |

Итог по Medium: с ~14.2 мс к ~8–10 мс на стартовом виде (и кратно меньше в плотной сцене, где раньше было 33–38 мс), т.е. ориентир 100+ fps на RTX 2070 SUPER при сохранении объёмных облаков, теней, Lumen GI и всей растительности.

## 4. Проверка

- **Editor build** (`ExoWorldEditor Win64 Development`): **Succeeded**.
- **`ExoSelfTest`** (headless): **626 проверок, 0 ошибок** (добавлены проверки: соответствие таблиц пресетов дефолтам, миграция ключей настроек, йо-хелперы движителей/гусениц, 5 новых проверок Stage 5.7 в `ExoSelfTestCommandlet.cpp` и +5 в грид-сьюте).
- **Упаковка**: `Scripts\package.ps1 -Config Development` — BuildCookRun exit=0, `Packaging\Development\Windows` (115 файлов, 3.33 ГБ).
- **Оконные замеры A/B (Editor `-game`, 1920×1080, 20 с после 12 с прогрева, GPU RTX 2070 SUPER, тот же спавн-вид; `Saved\QA\perf\*_ab.txt`, `Saved\Logs\qa_perf_*.log`)** — выполнены, когда пользователь закрыл игру (инструмент `Scripts\perf\qa_perf_ab.py`: свежий сейв-слот `QAPerf…`, `-ExoPerfLog`, патч `[ExoWorld.Settings]` через `EXO_SET` с восстановлением, защита от запуска при работающей игре):

  | Прогон | Устойчивые окна (после прогрева) | Среднее | 1% low | p95 | GT | Комментарий |
  |---|---|---|---|---|---|---|
  | **До** (0.10.2, Medium + старые ключи High) | t=6–12 с: 13.91–14.15 мс (70.7–71.9 fps) | **13.9 мс (71.8 fps)** | 64.5 fps | 15.0 мс | 3.4–4.3 мс | исходный базовый профиль |
  | **После, те же старые ключи** (`after_stale`) | t=6–9 с: 11.45–11.54 мс (86.7–87.3 fps) | **11.5 мс (~87 fps)** | 65–76 fps | 12.7–13.0 мс | 3.6–3.8 мс | −2.4 мс (−17 %), +15 fps на том же конфиге |
  | **После, настоящий Medium** (`after_medium`: 0.6 / TAA / VSM bias 2 / тени Medium / облака Medium) | t=6–18 с: 8.57–8.71 мс (114.8–116.7 fps) | **8.6 мс (~115 fps)** | 95.7–105 fps | 9.3–10.0 мс | 2.5–3.0 мс | **−5.3 мс (−38 %), +43 fps (+60 %)** к базовому замеру |
  | **Финал 0.10.3** (`final_medium`: Medium + HDR-задник, пост-обработка, «рыбий глаз», внутренний свет, свет/генераторы) | t=9–15 с: 8.61–8.85 мс (113.0–116.1 fps) | **8.7 мс (~114 fps)** | 90.5–98.7 fps | 9.5–10.1 мс | 2.8–3.3 мс | добавки Stage 5.8 не ухудшили кадр Medium (в пределах шума); стартовое окно t=3 с тяжелее (avg 55.8 мс, max 1303 мс — больше ассетов/актёров при загрузке) |

  Окно t=3 с (старт: первичный прайм чанков/компиляция шейдеров) остаётся тяжёлым: `max=1213 мс`, avg 33.8 мс — стартовый спайк не входит в задачу этого этапа. В `after_medium` `ExoGraphicsReport` подтвердил: `viewDist=0.60 shadowLevel=2 aaMode=2 r.AntiAliasingMethod=2 r.Shadow.Virtual.ResolutionLodBiasDirectional=2`. Поздние окна `after_stale` (t=12–21 с, 12.5–14.0 мс) сняты во время консольного отчёта `ExoGraphicsReport` (открытие консоли/ретраи в старом скрипте) — в новом скрипте консоль во время замера не используется.
  Сценарий повторных замеров: `python Scripts\perf\qa_perf_ab.py <tag> Medium " " 20` (конфиг как есть) или с `EXO_SET="ViewDistance=0.6;ShadowQuality=2;AntiAliasing=2;AA=1;GraphicsPresetApplied=1"`, `-ExecCmds` для точечных cvar (`r.VolumetricCloud.ShadowMap 1;;r.VolumetricCloud.SkyAO 1`, `Exo.Tree.WPO.Velocity 1`), `EXO_PROFILEGPU=1` для профиля проходов GPU в конце. Непроверенные визуально в рантайме пункты перечислены в разделах «unverified» документов агентов (вид облаков Medium без теней/AO, тени High 512, отсутствие «призраков» ветра в TAA, каденция скайлайта на рассвете/закате, 10 клубов тумана, отсутствие теней кустов/камней, визуал повёрнутых колёс/гусениц в живой игре).

## 5. Новые cvar'ы (все с авто-режимом по пресету, кроме отмеченных)

`Exo.Sky.CloudShadowMap`, `Exo.Sky.CloudSkyAO`, `Exo.Sky.CloudTracingMaxKm`, `Exo.Sky.CloudViewSampleScale`, `Exo.Sky.CloudShadowMapRes`, `Exo.Sky.MountainFog.MaxPuffs`, `Exo.Sky.SkyLightRecapture` (1), `Exo.Veg.ShrubShadows`, `Exo.Veg.WPO.CullCm`, `Exo.Veg.WPO.Velocity` (0), `Exo.Veg.CullScale` (1.0), `Exo.Tree.WPO.CullCm`, `Exo.Tree.WPO.Velocity` (0), `Exo.Tree.CullScale` (1.0), `Exo.Rock.Shadows` (0), `Exo.Water.UpdateHz` (-1). Изменены дефолты: `Exo.Sky.CaptureAngleDegrees` 0.9→2.2, `Exo.Sky.CaptureIntervalSeconds` 1.25→3.0.
