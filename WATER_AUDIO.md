# WATER_AUDIO — Water Sound, Underwater Audio, Ear Pressure & Dive/Waterfall QA (Stage 3, Agent A9)

Задача пользователя (item 3 + часть item 2): «Добавь звуки воды — волны около рек и небольшой шум воды, а также тихие лягушки около озёр и звук погружения под воду. Также добавь эффект давления на уши при погружении вглубь воды (чем глубже погружение, тем сильнее ощущается давление в ушах)». Плюс: проверить подводный вид **реальным** погружением (без debug-хука), проверить большой водопад вблизи и при необходимости поправить его визуал.

Всё, что описано ниже, — локальные (косметические, не реплицируемые) подсистемы: звук слышит только локальный игрок, на dedicated-сервере аудио-подсистема не тикает, визуальное давление — часть уже существующего подводного пост-процесса `AExoWorldEnvironment` (Agent A4).

---

## 1. Что добавлено / изменено

| Файл | Назначение |
|---|---|
| `Scripts/water/synthesize_water_audio.py` | numpy-синтез 10 оригинальных CC0 WAV (44.1 кГц / 16 бит / моно) + `audio_manifest.json`. |
| `SourceArt/Water/Audio/*.wav`, `audio_manifest.json` | Исходники звука (4.48 МБ, 50.78 с суммарно) + манифест (уровни, спектр, `loop_health`, лицензия). |
| `Scripts/water/build_water_audio_assets.py` | Импорт WAV в UE (`/Game/Audio/Water/S_Water_*` и `S_Frog_Croak_1..3`) как `SoundWave`; флаг `looping` для лупов; проверка чтением с диска; `import_report.json`. |
| `Scripts/water/run_water_audio.ps1` | Обёртка: `-Mode synth|import|all`; ждёт 10 с без процессов `UnrealEditor*`, затем запускает `Scripts/vegetation/run_ue_python.ps1` (`-AllowCommandletRendering`), ретраит при блокировке. |
| `Content/Audio/Water/*.uasset` | 10 импортированных `SoundWave` (2.67 МБ). |
| `Source/ExoWorld/Water/ExoWaterAudio.h/.cpp` | `UExoWaterAudioSubsystem : UTickableWorldSubsystem` — пространственные лупы/ваншоты, подводный кроссфейд, слой давления на уши, LPF, cvars, лог. |
| `Source/ExoWorld/Rendering/ExoWorldEnvironment.h/.cpp` | Расширение подводного апдейта A4: визуальный эффект давления от глубины (туннельное зрение/виньетка + «пульс ушей», темнее/синее, меньше насыщенность/блюм, больше SSAO, темнее экспозиция), точный restore. Логика A4 (tint/fog/restore) сохранена. |
| `WATER_RENDERING.md` | Аддендум §11 (визуал давления, QA погружения/водопада). |
| `WATER_AUDIO.md` | Этот документ. |
| `Docs/Screenshots/water_underwater_*.png`, `water_pressure_deep_10m_debug.png`, `water_waterfall*.png`, `water_audio_lake_shore.png` | Скриншоты QA (см. §6). |

Файлы других агентов (A3 `ExoHydrology*`/`WorldGen`, A8 `PlayerController`/`ChunkSubsystem`/`Manager`/`Voxel`, A4 `ExoWaterRenderer*`/`ExoWaterAtmosphere*`) **не редактировались**; `ExoWaterRenderer`/`ExoWaterAtmosphere`/`build_water_assets.py` не понадобилось менять (см. §7 про водопад).

---

## 2. Звуковой набор: синтез и манифест

Все звуки синтезированы процедурно (`numpy`, без сэмплов и сторонних аудио), поэтому принадлежат ExoWorld и выпущены как **CC0 1.0 Universal (Public Domain Dedication)**. Формат: 44.1 кГц, 16 бит PCM, моно WAV, детерминированный 1-LSB triangular dither.

Запуск: `python Scripts\water\synthesize_water_audio.py [--force]` (~1.8 с).

| Имя | Луп | Длит. | RMS / peak (dBFS) | Синтез (кратко) |
|---|---|---:|---|---|
| `S_Water_Stream_Loop` | да | 7.0 с | −20.0 / −4.0 | «Журчащий ручей»: три полосы шума 250–900 / 700–2200 / 1800–3500 Гц (tilt −1.5…−3 дБ/окт) со своими медленными AM; тихий hiss 3.2–6.8 кГц; низкое «бурление» 140–320 Гц; ~26 кластеров пузырьковых блипов (затухающие sine-чирп 350–1400 Гц с глиссандо ×1.08–1.55 вверх или вниз, 35–110 мс) + 9 одиночных «плюхов» 350–760 Гц. |
| `S_Water_LakeWaves_Loop` | да | 8.0 с | −25.0 / −10.2 | Мягкие волны озера: шум 70–1100 Гц (tilt −3 дБ/окт), огибающая прибоя 0.25 Гц (2 волны) + 0.375 Гц + 0.625 Гц; рябь 900–3400 Гц на гребнях; низкий «whump» 35–110 Гц; 3 мягких всплеска (волна разбивается) с пузырьками. |
| `S_Frog_Croak_1` | нет | 0.62 с | −19.0 / −4.7 | Одиночное «крууак»: пульс-трейн 33 Гц (перкуссивная форма импульса), тональный носитель 560 Гц с контуром высоты (подъём к 60 % слога → спад), 3 форманты 690/1240/2180 Гц, лёгкое дыхание. |
| `S_Frog_Croak_2` | нет | 0.80 с | −19.0 / −5.7 | Двусложное «риб-бит»: 37 Гц, 760 Гц, форманты 860/1420/2450 Гц. |
| `S_Frog_Croak_3` | нет | 1.04 с | −19.0 / −5.0 | Трёхнотное «риб-риб-бит»: 41 Гц, 660 Гц, форманты 760/1310/2280 Гц. |
| `S_Water_Frogs` | да | 12.0 с | −25.0 / −6.5 | Тихое болотное полотно: 9 дальних пульс-трейновых криков (430–820 Гц, 27–43 Гц, 1–3 слога) с коротким диффузным эхом + слабое ласковое полотно воды. (Опциональный ассет; в рантайме не используется — рантайм играет `S_Frog_Croak_*` по одному.) |
| `S_Water_Fall_Loop` | да | 6.0 с | −15.8 / −1.5 | Рёв водопада: 5 перекрывающихся полос шума 80–260 / 220–800 / 700–2000 / 1800–5000 / 4200–8000 Гц (tilt −1.5…−4.5 дБ/окт), турбулентная AM 0.3–3.2 Гц (периодический low-pass шум), «накат» 38–90 Гц (0.33/0.5/0.83 Гц) + 16 мягких низких «глотков» 95–240 Гц. |
| `S_Water_Underwater_Loop` | да | 8.0 с | −20.0 / −5.8 | Приглушённая подводная среда: давление- rumble 40–115 Гц (49 % энергии) + 110–300 Гц (44 %), тёмное тело 300–950 Гц, едва слышный «wash» 950–2400 Гц, 18 мягких bubble-блипов + 2 кластера (380–1100 Гц, низкочастотный фильтр 1500 Гц). |
| `S_Water_Dive_Splash` | нет | 1.32 с | −21.9 / −1.0 | Вход в воду: низкий thump (42→120 Гц, спад 110 мс), thud 55–320 Гц, broadband-всплеск 280–6500 Гц с «фламом» через 25 мс, spray-хвост 2.6–8 кГц, 43 восходящих пузырьковых чирпа 320–1500 Гц (плотность и громкость затухают к 1.05 с), gurgle-подложка 220–1100 Гц. |
| `S_Water_EarPressure_Loop` | да | 6.0 с | −20.7 / −4.0 | Слой давления: пульсирующий (0.33/0.5 Гц) низкочастотный рокот 35–110 Гц + синусы 48/60/84/96 Гц, тело 110–230 Гц, едва слышный тиннитус 3.3/3.9/4.6 кГц (биения 2 Гц, ~25 дБ ниже рокота). |

**Бесшовность лупов.** Каждый луп синтезируется на круговой временной оси ровно из N сэмплов: шумовые полосы фильтруются FFT длины N (циркулярная свёртка → результат N-периодичен по построению), все огибающие/осцилляторы используют целое число периодов на луп, дискретные события (пузыри, всплески, крики) добавляются с wrap-around. Поэтому кроссфейд не нужен — нет провала уровня и фазового шва. `audio_manifest.json → loop_health` документирует скачок на стыке (`seam_step`) против типичного шага сигнала (`p99_step`): у всех 7 лупов `seam_ok=true` (например, Stream: seam 0.042 при p99 шаге 0.062; LakeWaves: 0.0013 при 0.0139; EarPressure: 0.0028 при 0.0054).

**Уровни.** Loops: RMS −25…−14 dBFS, пики ≤ −1.5 dBFS; ваншоты: пики −5…−1 dBFS; клиппинга нет (`normalize` ограничивает peak ceiling, RMS-цель понижается при высоком крест-факторе: `Dive_Splash` RMS −21.9 при пике −1.0 из-за короткого транзиента). Относительные громкости дополнительно задаются рантайм-множителями (§4).

Манифест (`SourceArt/Water/Audio/audio_manifest.json`): `name`, `wav`, `sound_wave`, `loop`, `duration_s`, `description`, `peak_dbfs`, `rms_dbfs`, `spectrum` (доли энергии по 6 полосам), `loop_health`, `bytes`; корень — `license`, `origin`, `format`, `import_path`, `loop_method`.

---

## 3. Импорт в UE

```
.\Scripts\water\run_water_audio.ps1 -Mode import
```
`-Mode synth|import|all`, `-Force`. Скрипт ждёт окно 10 с без процессов `UnrealEditor*` (другие агенты запускают окна/командлеты на той же машине), затем вызывает `Scripts/vegetation/run_ue_python.ps1` (`-run=pythonscript -AllowCommandletRendering`), лог — `Saved/Logs/ExoWorld_water_audio_import.log`. При блокировке/ошибке — до 6 попыток.

`build_water_audio_assets.py`: для каждого `SourceArt/Water/Audio/*.wav` — `unreal.AssetImportTask` (`automated`, `replace_existing`, `replace_existing_settings`, `save=False`) → `AssetTools.import_asset_tasks` → `load_asset(... SoundWave)` → `looping = name.endswith("_Loop") or name == "S_Water_Frogs"` → `save_loaded_asset` → повторная загрузка с диска и проверка `looping`, `duration`, `sample_rate`, `num_channels` + наличие в Asset Registry. Сжатие/класс звука/аттенюация — дефолтные (аттенюация и громкость настраиваются в рантайме на `UAudioComponent`). Пишет `SourceArt/Water/Audio/import_report.json`.

Результат (`ExoWorld_water_audio_import.log`, 2:09 PM):
```
[ExoWaterAudio] sound S_Water_Stream_Loop       loop=True  7.0s  /Game/Audio/Water/S_Water_Stream_Loop.S_Water_Stream_Loop
[ExoWaterAudio] sound S_Water_Fall_Loop         loop=True  6.0s  ...
[ExoWaterAudio] sound S_Water_Dive_Splash       loop=False 1.32s ...
[ExoWaterAudio] SoundWaves imported: 10 / 10   loops: 6   one-shots: 4
[ExoWaterAudio] === ExoWorld Stage 3 water audio import: DONE in 0.3s (errors=0) ===
```
`import_report.json`: errors [], warnings []; все 10 ассетов: `sample_rate=44100`, `channels=1`, `registry_count=1`; лупы `True`: Stream, LakeWaves, Frogs, Fall, Underwater, EarPressure; ваншоты `False`: Croak_1..3, Dive_Splash.

---

## 4. Рантайм: `UExoWaterAudioSubsystem` (`Water/ExoWaterAudio.h/.cpp`)

`UTickableWorldSubsystem`, создаётся движком для `EWorldType::Game | PIE`; `IsTickable()` = false на dedicated-сервере. Локальный/косметический: ничего не репликуется и не сохраняется.

### 4.1 Пул голосов

Лениво (при первом валидном сэмпле) спавнится один скрытый `AActor` (`RF_Transient`, `SetReplicates(false)`, `SetActorHiddenInGame(true)`) с movable `USceneComponent`-корнем; к корню прикреплены 9 `UAudioComponent` (`NewObject<UAudioComponent>(Owner)`, `bAutoActivate=false`, `bAutoDestroy=false`, `RegisterComponent`). При `Deinitialize` всё останавливается, компоненты дерегистрируются, owner уничтожается; ассеты — в `UPROPERTY` кэше.

| # | Голос | Ассет | Тип | Дизайн-громкость | Диапазон |
|---:|---|---|---|---:|---|
| 0 | `stream` | `S_Water_Stream_Loop` | spatial | 0.55 (× closeness) | 1.5 м полной, 0 на ~15 м |
| 1 | `lake` | `S_Water_LakeWaves_Loop` | spatial | 0.42 (× closeness) | 2 м полной, 0 на ~19 м |
| 2 | `waterfall` | `S_Water_Fall_Loop` | spatial | 0.85 (× closeness) | 4 м полной, 0 на ~46 м |
| 3 | `underwater` | `S_Water_Underwater_Loop` | 2D | 0.58 × UnderwaterAmount | — |
| 4 | `earpressure` | `S_Water_EarPressure_Loop` | 2D | UnderwaterAmount × (0.15 + 0.50·P) | — |
| 5 | `splash` | `S_Water_Dive_Splash` | 2D one-shot | 0.85 | — |
| 6–8 | `frog0..2` | `S_Frog_Croak_1..3` | spatial one-shots | 0.12–0.30 | 4.5–18 м от камеры |

Spatial-голоса: `bAllowSpatialization=true`, `bOverrideAttenuation=true`, `AttenuationOverrides`: `bSpatialize=true` (3D-панорамирование/позиция), **`bAttenuate=false`** — дистанционная громкость считается кодом (линейная closeness-curve), поэтому слышимый радиус, кроссфейды и логированные множители точны и предсказуемы; `AttenuationShapeExtents`/`FalloffDistance` заполнены для диагностики (`0.15·Range`, `0.85·Range`). У 2D-голосов `bAllowSpatialization=false`.

Отсутствующий ассет: `LoadObject<USoundWave>(..., LOAD_NoWarn|LOAD_Quiet)` → один `Warning` в `LogExoWaterAudio` на имя, голос молча остаётся выключенным (target обнуляется), игра не падает. Загруженные ассеты логируются один раз: `sound asset loaded: /Game/Audio/Water/... (8.00 s, looping=1)`.

### 4.2 Тайминг и сглаживание

* Сэмплирование воды/целей — каждые **0.12 с** (`GWaterAudioUpdateInterval`); интерполяция громкостей/питча и применение к компонентам — каждый кадр (`SetVolumeMultiplier`/`SetPitchMultiplier` только при изменении > 0.0012 / 0.0015; `SetWorldLocation` при сдвиге > 1 см).
* Скорость изменения громкости: `1/0.45 с` (линейно, 0→1 за 0.45 с); питч — `FInterpTo(..., 3.0)`.
* `UnderwaterAmount` (0→1) — `1/0.35 с`; `EarPressure` — `FInterpTo(..., 3.0)` от сырого значения.
* Голос стартует при `TargetVolume > 0.004` (громкость нарастает с 0), останавливается при `Target ≤ 0.001` и текущей `≤ 0.002` спустя 0.25 с (fade-out). Старт/стоп логируются (`voice START …`, `voice STOP …`).
* Ваншоты (`splash`, `frog0..2`): `Stop()` при необходимости → `SetSound` → `SetWorldLocation` → `SetVolumeMultiplier` → `SetPitchMultiplier` → `Play()`; слот освобождается по мировому времени (`OneShotEndTime = now + duration/pitch + 0.30 с`).

### 4.3 Что и как сэмплируется

1. **Камера.** `World->GetFirstPlayerController()->PlayerCameraManager->GetCameraLocation()` → `UExoWaterSubsystem::QueryWaterAt(CamPos)` (реальный запрос; debug-хук `Exo.Water.DebugUnderwaterCm` сюда **не** входит). `SubmersionCm > 0` → `bCameraUnderwater`. `CurrentColumnDepthCm` — для логов.
   `Pressure = saturate((SubmersionCm − 70) / 1200)` (`ExoWaterAudio::ComputeEarPressureFromSubmersion` в `ExoWaterAudio.h`, общая формула для звука и визуала).
2. **Кольцо поверхности.** `GetColumnSurface(X,Y)` в центре и на 3 кольцах (4, 8, 12 м) × 16 направлений = 49 колонок. Для каждой мокрой колонки: `Loc = (X, Y, SurfaceZ + 25)`, `Dist = |CamPos − Loc|`, `Body`:
   * **flowing**: `Body==Stream || Body==River || (Speed ≥ 15 см/с && Body != Waterfall)` → `Gain = clamp(1 − (Dist − 100)/1300, 0, 1)`; выбирается колонка с максимальным `Gain`; `streamTarget = 0.55 · Gain`, `pitch = 0.92 + 0.18·clamp(Speed/120, 0, 1)`. Порог старта ≈ 14 м.
   * **Waterfall-body** колонки пропускаются (ими занимается скан водопада).
   * **still/calm**: `Speed < 10 см/с` → `Gain = clamp(1 − (Dist − 200)/1700, 0, 1)`; `lakeTarget = 0.42 · Gain` (× 0.6 для `Underground`); ближайшая спокойная колонка задаёт `NearestCalmDistance/SurfaceZ` (среда для лягушек, дистанция < 24 м). Если ручей ближе 7 м, `lakeTarget × 0.5` (устье реки не наслаивает два поверхностных слоя на полной громкости).
3. **Водопад.** `UpdateWaterfallCandidate`, скан 2 Гц:
   * baseline-гидрология `ExoHydrology::SampleColumn(seed, X, Y)`: грубая сетка 5 м в радиусе 60 м (25×25) + **тонкая сетка 1 м в радиусе 12 м (25×25)**; выбирается ближайшая колонка `Type == Waterfall`; если скан не нашёл ничего, последняя найденная колонка удерживается 2.5 с (гистерезис; дистанция пересчитывается от текущей камеры).
   * живые ячейки симуляции: `CollectCellsInBox(Cam ± (48 м, 48 м, Z −60…+40 м))`, фильтр `bWaterfall` (`CF_Waterfall`) и вертикальное окно `[CamZ − 1600, CamZ + 900]` см (отсекает подземные/глубинные ячейки). Живая ячейка предпочитается baseline, если она не дальше +3 м.
   * `Gain = clamp(1 − (Dist − 400)/4200, 0, 1)`; `fallTarget = 0.85 · Gain` (порог 46 м); `pitch = 0.97 + 0.06·clamp(Dist/4600, 0, 1)`. Смена источника/вход в радиус логируются (`waterfall source: …`).
   * Замечание: тонкая сетка добавлена после QA-находки — на грубой сетке 5 м узкая колонка водопада «пропадала» между узлами при ходьбе и громкость падала в 0 (`waterfall source out of range`); с тонкой сеткой + гистерезисом источник удерживается (проверено: 500 см → 0 см без провалов).
4. **Лягушки.** Среда: `!underwater && UnderwaterAmount < 0.4 && NearestCalmDistance < 24 м`. Первый запуск — через 1.0–2.5 с после появления у воды, далее каждые **3.0–8.5 с** (случайно): выбирается свободный слот из 3, случайный вариант `S_Frog_Croak_1..3`, позиция — случайный азимут, радиус **4.5–18 м** от камеры, `Z = SurfaceZ + 5..30 см` если в этой колонке спокойная вода на том же уровне (±120 см от `NearestCalmSurfaceZ`, иначе `NearestCalmSurfaceZ + 10..45 см` — защита от частично заполненных глубинных колонок); громкость **0.12–0.30**, питч **0.90–1.10**. Максимум 3 одновременных (при 3–8.5 с интервале и длине крика ≤ 1.04 с пересечения редки). Каждый крик логируется (`frog croak '…' at (x,y,z), dist, vol, pitch, slot`).
5. **Погружение/всплытие.** Переход `bCameraUnderwater: false→true`:
   * лог `DIVE: camera UNDERWATER - submersion … cm (column depth … cm), ear pressure …` + `splash: one-shot 'S_Water_Dive_Splash' started (2D at the listener, vol 0.85, pitch 0.96–1.04)`;
   * всплеск играет 2D-ваншотом (на слушателе); `S_Water_Underwater_Loop` и `S_Water_EarPressure_Loop` плавно нарастают (0.45 с).
   Переход `true→false`: лог `SURFACE: camera ABOVE water - dive time …, max submersion …, max ear pressure …`.
   Во время погружения при изменении сырого давления на ≥ 0.08 логируется `DEPTH: camera submersion … -> ear pressure … | ear layer target vol …, pitch …, underwater loop pitch …`.

### 4.4 Кроссфейд и микшер под водой

| Величина | Над водой | Под водой (UnderwaterAmount = 1) |
|---|---|---|
| `SurfaceScale = 1 − 0.80·UnderwaterAmount` | 1.0 | **0.20** (surface-лупы ×0.2; продолжают играть приглушённо) |
| `S_Water_Underwater_Loop` | 0 | **0.58** (× UnderwaterAmount) |
| Питч underwater-лупа | 1.0 | `1.0 → 0.88` по мере роста P |
| `S_Water_EarPressure_Loop` громкость | 0 | `UnderwaterAmount · (0.15 + 0.50·P)` → 0.15…0.65 |
| Питч ear-pressure лупа | 1.0 | `1.0 → 0.70` (lerp по P) |
| LPF на surface-голосах (stream/lake/waterfall) | 20 кГц (выкл) | `cutoff = lerp(20000, 520, UnderwaterAmount) / (1 + 1.6·P)`, пол `180 Гц` |

LPF использует `UAudioComponent::bEnableLowPassFilter / LowPassFilterFrequency` (поля задаются до `Play()` — движок копирует их в `FActiveSound`) и `SetLowPassFilterEnabled()/SetLowPassFilterFrequency()` (UE 5.9, команда активному звуку); вызовы только при изменении > 2 % / смене состояния. Пример из QA: при P = 0.27 → `lpf 356 Hz`; при P = 0.08 под водой → ~500 Гц.

### 4.5 Модель давления на уши (общая для звука и визуала)

```
Pressure = saturate((SubmersionCm − 70) / 1200)
```

| Глубина камеры под поверхностью | 0.5 м | 0.7 м | 1 м | 2 м | 3 м | 5 м | 8 м | 10 м | 12.7 м | ≥ 12.7 м |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Pressure | 0.00 | 0.00 | 0.03 | 0.11 | 0.19 | 0.36 | 0.61 | 0.78 | 1.00 | 1.00 |
| Ear layer target vol (под водой) | 0.15 | 0.15 | 0.16 | 0.20 | 0.25 | 0.33 | 0.46 | 0.54 | 0.65 | 0.65 |
| Ear layer target pitch | 1.00 | 1.00 | 0.99 | 0.98 | 0.97 | 0.95 | 0.92 | 0.90 | 0.87 | 0.87 |
| Underwater loop pitch | 1.00 | 0.99 | 0.99 | 0.98 | 0.97 | 0.95 | 0.93 | 0.91 | 0.88 | 0.88 |

Мёртвая зона < 0.7 м: при броде/нырянии у самой поверхности (камера на 5–60 см) давление 0, эффект не «дёргается». На 1–2 м — едва заметно; с 3–5 м — отчётливо; максимум с 12.7 м. При P=0 под водой ear-слой всё равно тихо звучит (0.15) — это «заложенность ушей» сразу после погружения.

### 4.6 CVars / команды / логи

| CVar / команда | По умолчанию | Значение |
|---|---|---|
| `Exo.Water.Audio` | 1 | 0 — мастер-выключатель: все голоса останавливаются, состояние сбрасывается (лог один раз `water audio disabled`). |
| `Exo.Water.AudioDebug` | 0 | 1 — каждые 2 с строка `[periodic]` в `LogExoWaterAudio`: глубина, давление, все громкости/питчи/статусы, LPF, источники, активные лягушки. |
| `ExoWaterAudioStatus` | — | Немедленный дамп состояния в лог. |

Категория лога — `LogExoWaterAudio` (объявлена в `ExoWaterAudio.h`, не трогает `Core/ExoLog.h`). Публичные геттеры для HUD/QA: `GetEarPressure()`, `GetCurrentSubmersionCm()`, `IsCameraUnderwaterAudio()`, `GetUnderwaterCrossfade()`, `GetVoiceVolume(Voice)`, `GetVoicePitch(Voice)`, `IsVoiceStarted(Voice)`, `GetStartedVoiceCount()`, `BuildStatusString()`.

---

## 5. Визуал давления на уши (`AExoWorldEnvironment`, расширение A4)

В `UpdateUnderwater` (каждый кадр) после `QueryWaterAt` (или debug-хука) считается `TargetPressure = ExoWaterAudio::ComputeEarPressureFromSubmersion(TargetDepthCm)`; `UnderwaterPressure` сглаживается `FInterpTo(..., 2.5)`. В `ApplyUnderwaterVisuals(Blend, DepthVis, Pressure)` к подводному грейду A4 добавляются (`PB = Pressure·Blend`):

| Параметр | Над водой | Под водой, P = 0 (A4) | Под водой, P = 1 |
|---|---|---|---|
| `VignetteIntensity` | 0.12 | 0.48 | **0.78** + пульс ±0.03 (`sin(2π·2.2 Гц·t)`), `UnderwaterPressureVignetteGain=0.30`, `PulseAmplitude=0.03`, `PulseHz=2.2` |
| `SceneColorTint` | override off | `(0.55, 0.85, 0.80)` | `× (0.78, 0.86, 0.98)` → `(0.43, 0.73, 0.78)` (темнее/синее) |
| `ColorSaturation` | 1.04 | 1.04 × 0.72 = 0.749 | 0.749 × (1 − 0.25) = **0.562** |
| `ColorContrast` | 1.10 | 1.10 × 0.86 = 0.946 | 0.946 (без изменений) |
| `AutoExposureBias` | −0.50 | −0.85 | −0.85 − 0.25 = **−1.10 EV** |
| `BloomIntensity` | 0.15 | 0.27 | 0.27 − 0.10 = **0.17** (пол 0) |
| `AmbientOcclusionIntensity` (SSAO) | 0.85 | 0.85 | 0.85 + 0.35 = **1.20** (`LumenAmbientOcclusionIntensity` остаётся 1.0) |
| `Sharpen` | 0.8 | 0.52 | 0.52 |
| Fog density | 0.0026 | `clamp(0.35 + 0.10·depth_m, 0.35, 1.25)` | то же + цвет тумана/альбедо темнее и холоднее на 28 % / 8 % × P |
| SkyLight intensity | 1.3 | 0.455 | 0.455 |

Все коэффициенты — `UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="ExoWorld|Underwater|Pressure")`: `UnderwaterPressureVignetteGain=0.30`, `UnderwaterPressurePulseAmplitude=0.03`, `UnderwaterPressurePulseHz=2.2`, `UnderwaterPressureSaturationDrop=0.25`, `UnderwaterPressureExposureBias=0.25`, `UnderwaterPressureBloomDrop=0.10`, `UnderwaterPressureAOBoost=0.35`, `UnderwaterPressureTint=(0.78,0.86,0.98)`. Геттер: `GetEarPressure()`.

**Восстановление.** Все значения выводятся из статических тунаблов (как у A4), поэтому при `UnderwaterBlend → 0` `RestoreUnderwaterBaseline()` возвращает точный исходный грейд/туман/свет (добавлено восстановление `AmbientOcclusionIntensity = AmbientOcclusionIntensity`); `UnderwaterPressure` сбрасывается в 0. Лог восстановления — прежняя строка A4 `underwater overrides restored to the static baseline (…)`.

**Логи.** Переход: `ExoWorldEnvironment: camera UNDERWATER depth=%.0f cm pressure=%.2f (blend target %.2f) …` / `camera ABOVE water - pressure target 0.00 …`; шаг давления ≥ 0.08 под водой: `underwater pressure %.2f at depth %.0f cm (vignette %.2f + throb, saturation x%.2f, exposure %.2f EV, AO %.2f, bloom %.2f)`.

FOV-сжатие не реализовано (у environment нет ссылки на камеру; можно добавить отдельно через `PlayerCameraManager`).

---

## 6. QA: доказательства, логи, скриншоты

Машина: RTX 2070 SUPER, окно 1280×720 (`capture_window.py` — PrintWindow), seed 12346, приватные слоты сохранения (`A9Dive`, `A9Fall2`, `A9Dive2`, `A9Dive3`, `A9Deep`, `A9Press`), 2026-12-28. Логи — в `%LOCALAPPDATA%\Temp\opencode\a9_*.log`.

### 6.1 Сборка и импорт
* Editor-сборка (`Scripts\build.ps1 -Target Editor`): `Module.ExoWorld.3.cpp` (включает `ExoWaterAudio.cpp` и `ExoWorldEnvironment.cpp`) + `Module.ExoWorld.1.cpp` (UHT `ExoWaterAudio.gen.cpp`) собраны без ошибок; финальный `UnrealEditor-ExoWorld.dll` 2:19:29 PM (сборка других агентов подхватила мои файлы; повторный `build.ps1` → `Target is up to date`). Единственная осечка сборки была в чужом файле (`ExoQualitySubsystem.cpp`, `TAutoConsoleVariable::Set`) — исправлена его владельцем, к A9 отношения не имеет.
* Импорт аудио: 10/10 SoundWave, errors=0 (§3).

### 6.2 Звук на озере (реальный запуск, `-ExecCmds="ExoWaterLake,Exo.Water.AudioDebug 1"`)
`a9_deep.log` (финальная сборка, слот A9Deep):
```
ExoWaterLake: lake r=72 m at (-49336, -5697), surface 16.4 m; teleported to shore (-46417, 2204, 1779), 266 m from the lake.
ExoWaterAudio: audio pool ready: 9 voices (5 target loops, 1 splash one-shot, 3 spatial frog one-shots), owner Actor_0, standalone/listen server
ExoWaterAudio: sound asset loaded: /Game/Audio/Water/S_Water_LakeWaves_Loop.S_Water_LakeWaves_Loop (8.00 s, looping=1)
ExoWaterAudio: voice START 'lake' (S_Water_LakeWaves_Loop, spatial): target vol 0.39, pitch 1.00, source (-46417, 2204, 1530)
ExoWaterAudio: voice START 'waterfall' (S_Water_Fall_Loop, spatial): target vol 0.36, pitch 1.01, source (-44750, -50, 1542)
[periodic] … lake dist=26cm lake[on vol 0.42 pitch 1.00] | waterfall dist=3464cm live sim cell (CF_Waterfall) at (-49050, -50, 420) waterfall[on vol 0.23 pitch 1.02] … frogs active=0/3 (calm water nearest 26 cm)
```
Лягушки (из `a9_dive.log`, тот же слот у озера):
```
sound asset loaded: /Game/Audio/Water/S_Frog_Croak_1.S_Frog_Croak_1 (0.62 s, looping=0)
frog croak 'S_Frog_Croak_1' at (-45564, 776, 1512), 1664 cm from camera, vol 0.14, pitch 0.98, slot 0 (next in 3.0-8.5 s)
frog croak 'S_Frog_Croak_2' at (-47330, 2324, 1516), 922 cm from camera, vol 0.13, pitch 1.05, slot 0
frog croak 'S_Frog_Croak_3' at (-45848, 1836, 1524), 675 cm from camera, vol 0.18, pitch 0.96, slot 0
```
Стрим/ручей (слот A9Dive3, ходьба вдоль протоки): `stream[on vol 0.55 pitch 0.95]` при `stream dist=19cm speed=21cm/s`; ранее `stream[on vol 0.40 pitch 0.93] dist=456cm speed=4cm/s`, `stream[on vol 0.08 pitch 0.94] dist=1201cm speed=16cm/s`; при уходе — `voice STOP 'stream' … target silent`.

### 6.3 Реальное погружение (без debug-хука)
`a9_dive2.log` (сборка 2:19:29, слот A9Dive2, `ExoWaterLake` → ходьба в воду `hold w` → погружение `Ctrl`, озеро в центре `(-49336, -5697)`, вода после активной симуляции `SurfaceZ 800 см`, дно 500 см → столб 300 см):
```
DIVE: camera UNDERWATER - submersion 5 cm (column depth 300 cm), ear pressure 0.00, surface Z 800 cm, camera (-49336, -5697, 795)
splash: one-shot 'S_Water_Dive_Splash' started (2D at the listener, vol 0.85, pitch 0.98)
voice START 'underwater' (S_Water_Underwater_Loop, 2D): target vol 0.20, pitch 1.00
voice START 'earpressure' (S_Water_EarPressure_Loop, 2D): target vol 0.05, pitch 1.00
ExoWaterAudio: DEPTH: camera submersion 166 cm (column 300 cm) -> ear pressure 0.08 | ear layer target vol 0.19 pitch 0.98, underwater loop pitch 0.99
ExoWorldEnvironment: underwater pressure 0.08 at depth 166 cm (vignette 0.50 + throb, saturation x0.71, exposure -0.87 EV, AO 0.88, bloom 0.26).
ExoWorldEnvironment: camera ABOVE water - pressure target 0.00, blending back to the static grade/fog over 0.25 s.
ExoWorldEnvironment: underwater overrides restored to the static baseline (fog density 0.0026, falloff 0.200, maxOpacity 0.65, start 4500 cm, skylight 1.30, saturation 1.04, contrast 1.10, vignette 0.12, bias -0.50).
ExoWaterAudio: SURFACE: camera ABOVE water - dive time 5.6 s, max submersion 171 cm, max ear pressure 0.08
```
(в `a9_dive.log` первое погружение: `DIVE submersion 10 cm (column depth 200 cm)`, `max submersion 55 cm`, `SURFACE dive time 1.0 s`; в `a9_dive3.log`: `DIVE submersion 4 cm (column depth 100 cm)`, `SURFACE dive time 2.4 s, max submersion 10 cm` — все переходы реальные, `QueryWaterAt`.)

**Глубокое погружение (транзиент 961 см, `a9_dive.log`, слот A9Dive):** `ExoTeleport -49336 -5697` в центр озера, пока активные колонки ещё не перецентрированы (капсула на дне: `terrain height 474 + 140`), `QueryWaterAt` вернул столб 1156 см:
```
ExoTeleport: (-49336, -5697, 614) [terrain height 474 + 140].
ExoWorldEnvironment: camera UNDERWATER depth=961 cm pressure=0.74 (blend target 1.00) - blending underwater visuals + ear pressure in over 0.25 s.
ExoWaterAudio: DIVE: camera UNDERWATER - submersion 961 cm (column depth 1156 cm), ear pressure 0.74, surface Z 1643 cm, camera (-49336, -5697, 682)
ExoWaterAudio: splash: one-shot 'S_Water_Dive_Splash' started (2D at the listener, vol 0.85, pitch 0.97)
ExoWaterAudio: voice START 'underwater' (2D): target vol 0.23, pitch 0.97   (нарастает до 0.54…0.58)
ExoWaterAudio: voice START 'earpressure' (2D): target vol 0.11, pitch 0.92
… [periodic] underwater=1 submersion=96cm column=300cm pressure=0.27(raw 0.02) uwCrossfade=1.00 surfaceScale=0.20 started=7 |
   lake[on vol 0.08 pitch 1.00 lpf 356Hz] | waterfall[on vol 0.10 pitch 1.00 lpf 356Hz] | underwater[on vol 0.54 pitch 0.98] | earpressure[on vol 0.31 pitch 0.94] | splash[on vol 0.85]
ExoWaterAudio: SURFACE: camera ABOVE water - dive time 1.2 s, max submersion 961 cm, max ear pressure 0.74
```
Здесь видно всю цепочку давления: P=0.74 на входе → LPF surface-голосов 356 Гц (по сглаженному P=0.27 → `520/(1+1.6·0.27)=357`), поверхностные лупы ×0.2 (0.42·0.2=0.08), ear-слой 0.31/pitch 0.94, underwater 0.54/pitch 0.98; после всплытия — `voice STOP 'earpressure'/'underwater'`, восстановление baseline. Из-за быстрого всплытия (капсула вытолкнулась за 1.2 с) сглаженное давление не успело дойти до 0.74 (пик сглаженного 0.27); по формуле при устойчивом P=0.74 ear-слой = 0.52 / pitch 0.78, LPF ≈ 236 Гц.

> **Важная находка (вне зоны A9, для A8/A3).** На текущей сборке устойчивое реальное погружение ограничено **~1.7–2.0 м** (P ≤ 0.11): активные колонки симуляции имеют вертикальный диапазон `[focus.Z − VerticalBelowCm(800), focus.Z + VerticalAboveCm(200)]`, поэтому при погружении камеры верхние ячейки столба (выше `focus.Z + 200`) выпадают из активной зоны, и `QueryWaterAt` сообщает всё меньшую глубину — камера «всплывает» на обрезанной поверхности. В глубокой котловине (центр озера, база 1643 см / дно 474 см) после активации колонок поверхность становится 800 см (столб 300 см); это же порождает внутренние `CF_Waterfall`-ячейки в котловине (рендер: `chunk (-17,-2) … waterfall 260 v / 130 t z[502..966], markers 48`, `chunk (-16,-2) … waterfall 44 v/22 t z[-340..-76]`) и «плавающие» обрезанные листы воды. Чтобы эффект давления на уши реально доходил до глубоких значений в игре, нужно поднять `FExoWaterSimSettings::VerticalAboveCm` (например, до ~1500 см) или привязать Z-диапазон активных колонок к baseline-поверхности, а также не допускать сброса уровня глубоких озёр при активации колонок. Аудио/визуал давления корректно масштабируются с той глубиной, которую возвращает `QueryWaterAt` (проверено на 5 см, 118 см, 166–173 см, 961 см).

### 6.4 Водопад (`-ExecCmds="ExoWaterWaterfall,Exo.Water.AudioDebug 1"`, `a9_fall2.log`, сборка 2:19:29)
```
ExoWaterWaterfall: teleporting to waterfall at (-42900, 15300), surface 12.8 m, depth 60 cm, flow 154 cm/s; standing on dry bank at (-43119, 15858, 1638), 6 m from the fall, facing it.
waterfall source: hydrology Waterfall column at (-42819, 15458, 1328), 500 cm from camera (scan: 5 hydrology fall columns, no live fall cell)
voice START 'waterfall' (S_Water_Fall_Loop, spatial): target vol 0.83, pitch 0.98, source (-42819, 15458, 1328)
voice START 'stream' (S_Water_Stream_Loop, spatial): target vol 0.19, pitch 0.92, source (-42963, 15074, 1125)
```
После подхода вплотную (`hold w 700`): `waterfall dist=0cm hydrology Waterfall column at (-42932, 15361, 1288) waterfall[on vol 0.85 pitch 0.97] | stream dist=455cm … stream[on vol 0.40 pitch 0.93]` — источник не пропадает (до фикса тонкой сетки был ложный обрыв: `waterfall source out of range (> 46 m; scan found 0 fall columns)` при неподвижном водопаде в 4.4 м).

**Что за водопад и что с визуалом.** `ExoWaterWaterfall` (A8) ведёт к ближайшей к спавну baseline-колонке `EExoWaterBody::Waterfall` — это порожистый участок ручья (глубина 60 см, поток 154 см/с, перепад ступенями по 40–80 см на ячейку), а не высокий водопад со скальным срывом. Визуально (`Docs/Screenshots/water_waterfall.png`, `water_waterfall_lakeshore_cascade.png`):
* порожистый ручей рисуется плоским листом `MI_Water_River` с пеной на быстрине/ступенях — без «стены кубов», без лестницы вертикальных слабов, без разрывов; `ExoWaterRenderer` для него не эмитит waterfall-секцию (симуляция не ставит `CF_Waterfall`, т.к. перепад на ячейку < 45 см) — это корректное поведение по правилу QAW;
* вертикальные `CF_Waterfall`-грани в этой локации отсутствуют (`waterfall 0 v/0 t`, `markers 0`), `AExoWaterAtmosphere` туман водопада здесь не спавнит (нет маркеров) — туман озера работает как раньше (`ExoWaterAtmosphere: targets=1 active=1`);
* у прибрежного каскада в озеро (наблюдался в `water_waterfall_lakeshore_cascade.png`: белый пенный жёлоб по камням, `chunk (-14,-1) waterfall 132 v/66 t, markers 33`) вертикальные грани и пена выглядят нормально;
* **высокого/большого водопада рядом со спавном в текущей гидрологии нет**; «большие» waterfall-секции, которые выдаёт рендер, — это `CF_Waterfall`-ячейки внутри глубокой котловины озера (следствие обрезки столбов, §6.3), а не живописный водопад. Поэтому `ExoWaterRenderer`/`ExoWaterAtmosphere`/`build_water_assets.py` я не менял; если A3 добавит настоящий высокий водопад, текущая логика (грани только для `CF_Waterfall`, высота ≤ 450 см, маркеры ≥ 150 см → виспы тумана) уже готова, но её стоит перепроверить на таком объекте.

### 6.5 Скриншоты (`Docs/Screenshots/`)

| Файл | Что видно |
|---|---|
| `water_audio_lake_shore.png` | Стартовый вид `ExoWaterLake` (финальная сборка, слот A9Dive3): берег, бирюзовая вода, HUD (FPS 50–60 в этот момент). |
| `water_underwater_dive.png`, `water_underwater_deep.png` | **Реальное погружение** `Ctrl` (слот A9Dive3, сборка 2:19:29): камера на 4–10 см под поверхностью (ватерлиния режет экран; это настоящий `QueryWaterAt`, но место у берега частично обрезано симуляцией — см. §6.3). |
| `water_underwater_restored_a9.png` | Вид после всплытия (восстановление baseline). |
| `water_pressure_deep_10m_debug.png` | **Визуал давления на 10 м** через существующий debug-хук A4 `Exo.Water.DebugUnderwaterCm 1000` (P = 0.77): тёмный сине-зелёный кадр, сильная виньетка/туннельное зрение, пониженные насыщенность/экспозиция/блюм, лог `camera UNDERWATER depth=1000 cm pressure=0.77`. Это не реальное погружение, а демонстрация силы эффекта (реальное ограничено ~1.7–2 м, §6.3). |
| `water_waterfall.png` | `ExoWaterWaterfall`, подход вплотную к порогу: плоский лист ручья с пеной на быстрине, без вертикальных слабов. |
| `water_waterfall_lakeshore_cascade.png` | Прибрежный каскад в озеро (белый пенный жёлоб по камням) — пример вертикального `CF_Waterfall`-спуска. |

### 6.6 Производительность
* Аудио: 9 голосов `UAudioComponent`, 5 лупов + 3 редких ваншот-слота; сэмплирование 49 колонок `GetColumnSurface` каждые 0.12 с + скан водопада (≈1250 `SampleColumn` 2 раза в секунду, tile-cache гидрологии) + 37 интерполяций в кадр. Замеров в профайлере не делал; оценочно < 0.05 мс на сэмпл, микшер — штатный аудиопоток UE. HUD FPS в тестовых прогонах 50–150 (зависит от сцены и параллельных запусков других агентов), влияния аудио на FPS не наблюдалось. Визуал давления — те же поля `FPostProcessSettings`, что уже обновляет A4 (нулевая дополнительная стоимость; `sin` раз в кадр).

---

## 7. Ограничения, риски, что осталось

1. **Аудио не прослушано «ушами».** AI не может слушать звук: проверены синтез (нет клиппинга/NaN, RMS/пики, спектральные доли, `seam_ok`), импорт (10/10, `looping`, длительности), рантайм-логика (голоса стартуют/стопаются, громкости/питчи/LPF/источники/лягушки) и отсутствие ошибок в логах. Субъективное качество тембра (насколько «похоже на ручей/лягушку/водопад») — на слух человека; все параметры синтеза и микса задокументированы и легко правятся (`synthesize_water_audio.py`, базовая громкость в `MakeVoiceDescs()`).
2. **Глубокое погружение в игре ограничено симуляцией** (~1.7–2 м, P ≤ 0.11) — см. §6.3. Звук/визуал давления готовы к большим глубинам (проверено на P = 0.74/0.77), но в реальной игре эффект «чем глубже — тем сильнее» полностью раскроется только после расширения вертикального диапазона активных колонок (A8) / стабилизации глубоких озёр (A3/A8).
3. **Глубокие котловины озёр** сейчас дают обрезанные/плавающие листы воды и внутренние `CF_Waterfall`-секции; аудио-подсистема в таких местах может слышать «водопад» из внутренней ячейки (например, `live sim cell at (-49050, -50, 420)`) — это симптом той же проблемы симуляции. После её исправления фантомные источники исчезнут; вертикальный фильтр живых ячеек `[CamZ − 1600, CamZ + 900]` уже отсекает самые глубокие.
4. **Водопад у спавна — порог, а не высокий срыв** (§6.4); визуал вертикальных граней на большом водопаде не проверен вблизи, т.к. подходящего объекта в текущей гидрологии нет. Фиксы визуала не потребовались.
5. **Качество воды в QA-прогонах**: `ExoQuality` в новых сборках автоматически применил пресет **Medium (1)** (`waterQ=1`, Lumen GI/Refl off, volFog 0) — на скриншотах A9 качество воды/света ниже, чем в ранних QAW-снимках (High). Это не влияние A9.
6. **Работа с целью** `Exo.Water.Audio 0` во время игры останавливает и сбрасывает голоса; при повторном включении голоса стартуют заново (с 0). `ExoWaterAudioStatus`/`AudioDebug` — только для отладки.
7. В `ExoWaterAudio` нет отдельных настроек громкости по категориям (музыка/эффекты) — используется мастер-шина UE по умолчанию; при необходимости можно добавить `SoundClass`/`SoundMix`.
8. **Что не трогал**: `ExoWaterRenderer.*`, `ExoWaterAtmosphere.*`, `build_water_assets.py`, `ExoHydrology*`, `ExoPlayerController*`, `ExoWorldManager*`, `ExoChunkSubsystem*`, `ExoVoxel*` — без изменений. `STAGE_3_ASSET_SOURCES.md` не редактировал (интегратор обновляет): при желании добавить строки — `SourceArt/Water/Audio/S_Water_*` + `S_Frog_Croak_1..3` (10 WAV, 4.48 МБ, CC0 1.0, процедурный синтез `Scripts/water/synthesize_water_audio.py`) → `Content/Audio/Water/*.uasset` (2.67 МБ).

---

## Stage 5.5 (Agent AUDIO): quieter/softer water, smooth gain envelope

Implemented in Stage 5.5, full details and QA evidence: **STAGE_5_5_AUDIO.md**.

* /Game/Audio/Water WAVs re-synthesised softer/darker/lower RMS (stream -20.0 -> -23.0 dBFS RMS, energy > 1.5 kHz 24.6% -> 4.3%; lake -25.0 -> -27.5; waterfall -15.8 -> -18.4, > 1.5 kHz 16.7% -> 2.5%; underwater -22.0; ear pressure -22.7; splash peak -3 dBFS). Seamless circular loops unchanged (all loop_health.seam_ok == true). Imported via Scripts/audio/import_audio_stage55.py (92 SoundWaves total, 0 errors).
* ExoWaterAudio base volumes lowered 4-5 dB: stream 0.34 (was 0.55), lake 0.25 (0.42), waterfall 0.46 (0.85), underwater 0.34 (0.58), ear pressure 0.40 (0.65), splash 0.60 (0.85), frogs 0.16 (0.25).
* No abrupt on/off: target gain = smootherstep distance curve (ExoWaterAudio::ComputeDistanceGain: 1.0 within full radius -> 0.0 at the audible radius), smoothed per frame by an asymmetric exponential follower (StepGainEnvelope: attack tau 0.45 s -> 95% in 1.35 s, release tau 0.60 s -> 5% in 1.80 s; 0.22/0.32 s for the 2D underwater/ear layers). Sources that disappear fade out over ~1.8 s; loops always start from silence and ramp in.
* Distance low-pass (ComputeDistanceLowPassHz: 20 kHz near -> 3 kHz at the audible radius), combined with the underwater / ear-pressure low-pass. 4th sampling ring at 1600 cm so the lake radius is sampled. Lake duck near a river mouth blended smoothly over 600-850 cm.
* ExoWaterAudioStatus / Exo.Water.AudioDebug 1 now print the envelope constants and per-voice ol cur/target gain cur->target pitch lpf.
* Selftests: ExoWaterAudio::SelfTests(OutPass, OutFail) (also runnable in-game via console ExoAudioSelfTest).
