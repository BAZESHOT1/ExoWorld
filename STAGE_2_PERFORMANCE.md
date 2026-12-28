# Stage 2 / 2.5 — Производительность

Замеры на машине разработки: **RTX 2070 SUPER**, Windows, UE 5.9 Development Editor (`UnrealEditor.exe ... -game -windowed -ResX=1280 -ResY=720`), seed `12346`, слот с `ResetSave=1`, окно 36 с после старта (шейдеры и стриминг завершены). FPS читается из HUD (`FPS`), GPU-тайминги — `stat unit`/`stat gpu` (агент M, см. `RENDERING_QUALITY.md`).

## 1. Итог (1280×720, лес у спавна / луг)

| Метрика | До Stage 2.5 (Stage 2.5 pre-render) | После (Stage 2.5 final) |
|---|---|---|
| FPS на спавне (луг у леса) | 40–48 | **65–71** (3 замера: 65/65/65, затем 65+; финальный прогон 71) |
| FPS в лесу / на кромке леса | ~35–45 | **60–68** |
| Frame time (`stat unit`) | ~21–25 мс | **15.4 мс** (Game 3.54, Draw 15.42, RHIT 1.80, **GPU 14.91 мс**) |
| Внутреннее разрешение | 1280×720 (неявно) | **100.0% (1280×720)**, dynamic-res off, явно зафиксировано |
| VSM warning «Non-Nanite Marking Job Queue overflow» | 1 раз за прогон | **0** на 1280×720 (появляется только при 2560×1000) |
| Трава (HISM inst) | 123 178 (61 589 пучков) | то же (плотность не срезали) |
| HISM всего | 36 компонентов / 249 222 инстанса | то же |

> Важно: прирост FPS получен **без снижения разрешения** (75% screen percentage давал лишь +17% FPS при −44% пикселей и отвергнут) и без отключения Lumen GI/теней.

## 2. Что дало ускорение

| Изменение | Эффект |
|---|---|
| `M_ExoMaster`: статические свитчи + planar-проекция для soil/sand | turf/soil **458 PS / 27 сэмплов → 332 PS / 7 сэмплов**; stone ~316/15; металлы 300/15; руды 293/12 |
| Lumen: SPG `DownsampleFactor 16→32`, `RadianceCache.ProbeResolution 32→16` | −0.4 −0.4 мс (визуально эквивалентно), в комбинации с VSM bias: 55→60 FPS на тяжёлом виде |
| VSM: `ResolutionLodBiasDirectional -0.5→0`, `SMRT 4×2`, `NonNanite.IncludeInCoarsePages=0`, `CoarsePagePixelThresholdDynamic=32` | −0.45 мс; исчезло предупреждение VSM на 720p |
| Lumen reflections: half-res downsample 2, `TranslucencyReflections.FrontLayer=0`, foliage roughness 0.1 | снижение стоимости отражений |
| SkyLight: заморозка real-time capture после 4 циклов | убран постоянный захват скайлайта |
| Streaming Pool 3000→4096 МБ | 4K-текстуры Frostscape (75 шт.) без вытеснения |
| Нативные 100% + TSR history 100% + `Sharpen 0.80` (вместо history 200%) | −0.6 мс при том же визуальном качестве |
| Наши меши: Nanite для лиственных (9 мешей) + Frostscape Hemlock (Nanite) | меньше non-Nanite нагрузки на VSM/отрисовку |
| Пост-процесс: grain 0, bloom 0.35→0.15, vignette 0.3→0.12, flares/chromatic/mblur/DoF off, fog 0.0045→0.0026, Mie 0.004→0.0025, volumetric fog 16px/64Z/2 super | легче и чётче картинка |

Полная таблица конфига и cvars — в `RENDERING_QUALITY.md`.

## 3. Где уходит кадр (тяжёлый вид, GPU мс, агент M)

| Рычаг | Выигрыш/цена |
|---|---|
| Lumen GI off | −3.7 мс (оставлен включён — даёт глубину освещения) |
| Трава скрыта (`ExoVegDensity 1 1 0`) | −1.9 мс (+ доля в RenderVelocities 2.4–3.1 мс) |
| VSM выключен (CSM) | **+1.2 мс хуже** — VSM оставлен |
| TAA вместо TSR | −1.1 мс, но шумнее/ghosting на ветру; FXAA −1.25 мс, но алиасинг |
| `r.ScreenPercentage 75` | −2.9 мс (+17% FPS) — отклонено из-за мыла |
| `r.Lumen.TraceMeshSDFs 0` | −0.6 мс, но меняется яркость — отклонено |
| skyfreeze / shortAO / SMRT / pages / fog | ≈0 в пределах шума |

**Оставшиеся узкие места:** Lumen GI (~3.7 мс), TSR+velocities (~4 мс), трава (~1.9 мс + velocities). Резервы на будущее: `GrassFar` 75→62 м или `GrassDetailed` 28→24 м (C++ `ExoVegetationSubsystem`), `r.Lumen.TraceMeshSDFs 0` с компенсацией яркости, TAA как fallback.

## 4. Генерация мира и растительности (CPU, фоновые джобы)

| Задача | Время |
|---|---|
| `FExoWorldGenerator::GenerateChunk` (с геологией), seed 20261227, 32³ | ~5–7 мс/чанк (offline ~4.2–7.0) |
| `FExoVegetationGenerator::GenerateChunk`, 50 см трава, 121 чанк seed 12346 | **2.6 мс средн.** (p50 2.5, p95 3.6, p99 4.0, max 4.1) на поверхности; пустые чанки <0.05 мс |
| `ExoSelfTest` (50 чанков + вся верификация) | ~5.5–6.0 мс/чанк вместе с террейном, весь тест ~3–5 с |
| Мешинг LOD0 типичного чанка | 1.4–3.1 мс (HUD `mesh 0.8/1.6…3.1/3.9`) |
| `FExoChunkMesher` + `UV1` (ExoTurf) | входит в мешинг, прирост <0.1 мс |
| Пост-загрузка чанка (HISM-инстансы) | `gen 8.8/9.5 … 14.4/9.6 мс` в HUD в первые секунды; стабильно 0.8–3.1 мс |

Память: HUD `Mem 1052 MB` (мир+рендер), рабочий набор процесса `UnrealEditor.exe` ~3.6–4.2 ГБ (4K-текстуры Frostscape + Lumen + Nanite). Размер ассетов: `Content/Frostscape` 969 МБ (пак пользователя), `SourceArt/Vegetation/Generated` 43.3 МБ (46 glTF), `SourceArt/Vegetation/Raw+Prepared` ~160 МБ, `Content` без Frostscape ~1.1 ГБ.

## 5. Бюджеты растительности

| Слой | Кол-во | Треугольники/меш | Примечание |
|---|---|---|---|
| Хвойные (Frostscape Hemlock A–F) | 6 мешей, Nanite | 7 498–16 923 | родные материалы + Pivot Painter ветер |
| Лиственные (birch/oak/beech) | 9 мешей (2 вар. + lod), Nanite | 16 458–25 930 detailed; 2 442–2 762 lod | 3D-розетки/пуфы, WPO от MPC_ExoWind |
| Кусты (Frostscape Fern/Bush) | 8 мешей, Nanite | 1 820–7 269 | папоротники/кусты |
| Трава (Frostscape Grass A/B) | 2 меша (не Nanite) | 135 / 75 | HISM, без теней/DF, масштаб ×1.68–3.09 |
| Процедурные fallback (хвойные/трава/кусты Poly Haven/топор) | 22 меша | 86–25 930 | не в активном манифесте кроме fallback |

Плотность (seed 12346, 121 поверхностный чанк): LUSH 1144 травы/чанк (max 2792), Grassland 1842 (LUSH 2162, max 2744), Woodland 1026 (LUSH 1627), BARE 11 [1–20]; кусты 4.2–8.6/чанк по биомам; деревья 1–6.5/чанк. Кап `MaxGrassPerChunk=4200`.

## 6. Проверки и ограничения замеров

- Замеры FPS — по HUD (обновляется раз в ~0.5 с) на 1280×720; при 2560×1000 (случайный ресайз окна) появляется VSM-предупреждение и FPS ниже — профиль High не рассчитан на 1440p+ без снижения качества VSM.
- Многоклиентский сетевой нагрузочный тест (64 бота) не проводился; сеть растительности добавляет ≤1100 байт на батч (≤12 событий).
- Профилирование на других GPU/CPU не выполнялось; все цифры — на машине разработки.
