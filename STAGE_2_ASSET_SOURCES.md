# STAGE 2 ASSET SOURCES — растительность, материалы, звуки

Все сторонние ассеты Stage 2 («Растительность») загружены только из двух CC0- библиотек:
**Poly Haven** и **ambientCG**. Лицензия обеих — **CC0 1.0 Universal (Public Domain Dedication)**;
никаких pirated / non-CC0 / attribution-required ассетов не использовано. Звуки синтезированы
с нуля (оригинальные, CC0). Производные текстуры и подготовленные меши собраны скриптами
`Scripts/vegetation/*` из перечисленных ниже CC0-исходников.

Проверка лицензионных страниц выполняется автоматически в `Scripts/vegetation/fetch_vegetation_assets.py`
и фиксируется в `SourceArt/Vegetation/source_manifest.json` (`license_test`):

| Библиотека | License URL | HTTP | CC0 подтверждён | Текст лицензии |
|---|---|---|---|---|
| Poly Haven | https://polyhaven.com/license | 200 | да (`mentions='CC0'`) | https://creativecommons.org/publicdomain/zero/1.0/ |
| ambientCG | https://ambientcg.com/license | 200 | да (`mentions='CC0'`) | https://creativecommons.org/publicdomain/zero/1.0/ |

Объём скачанного: **63.8 МБ** на диске в `SourceArt/Vegetation/Raw/` (66.9 МБ по отчёту
`fetch_vegetation_assets.py`, 56.1 МБ по `source_manifest.json` без учёта временных zip; сами zip
после распаковки удаляются). Бюджет < 500 МБ соблюдён с большим запасом.

---

## 1. Poly Haven — скачанные модели (1k glTF, CC0)

Источник: `https://api.polyhaven.com/files/<id>`, пакет `gltf/1k` (`.gltf` + `.bin` + `textures/*_1k.jpg`).
Авторы указаны как в `https://api.polyhaven.com/info/<id>`.

| Asset id | Название | Авторы | URL | Файлы / размер | Использование (итог) |
|---|---|---|---|---|---|
| `shrub_01` | Shrub 01 | Rico Cilliers | https://polyhaven.com/a/shrub_01 | 5 файлов, 6.9 МБ | `SM_Shrub_shrub_broad_0` (2 перекрещенные полосы, vertex-cluster decimation 156k→5.5k тр.) + `SM_Shrub_shrub_broad_lod`; текстуры `T_shrub_01_*` |
| `shrub_02` | Shrub 02 | Rico Cilliers | https://polyhaven.com/a/shrub_02 | 5 файлов, 2.0 МБ | `SM_Shrub_shrub_thicket_0/1`, `SM_Shrub_shrub_tall_0/1`, `_thicket_lod`, `_tall_lod` (4 варианта куста из 4 узлов источника); текстуры `T_shrub_02_*` |
| `shrub_03` | Shrub 03 | Rico Cilliers | https://polyhaven.com/a/shrub_03 | 5 файлов, 1.6 МБ | `SM_Shrub_shrub_low_0` (4 саженца объединены в пятно) + `_low_lod` (decimation 8.3k→0.65k); текстуры `T_shrub_03_*` |
| `shrub_04` | Shrub 04 | Rico Cilliers | https://polyhaven.com/a/shrub_04 | 5 файлов, 1.9 МБ | скачан как запасной источник (в финальном manifest не используется) |
| `shrub_sorrel_01` | Shrub Sorrel 01 | Rico Cilliers | https://polyhaven.com/a/shrub_sorrel_01 | 5 файлов, 1.2 МБ | скачан как запасной источник (в финальном manifest не используется) |
| `fern_02` | Fern 02 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/fern_02 | 5 файлов, 1.1 МБ | `SM_Shrub_shrub_low_1` (3 папоротника объединены в куст); текстуры `T_fern_02_*` |
| `nettle_plant` | Nettle Plant | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/nettle_plant | 5 файлов, 2.5 МБ | `SM_Shrub_shrub_broad_1` (6 растений, масштаб ×2.6, decimation 31k→6.5k); текстуры `T_nettle_plant_*` |
| `grass_medium_02` | Grass Medium 02 | Rico Cilliers | https://polyhaven.com/a/grass_medium_02 | 5 файлов, 0.8 МБ | `SM_Grass_grass_tall_0/1`, `SM_Grass_grass_dry_0/1` (+ `_lod`); текстуры `T_grass_medium_02_*` и `dry_diff` → `T_grass_medium_02_dry_D` |
| `grass_bermuda_01` | Grass Bermuda 01 | Rico Cilliers | https://polyhaven.com/a/grass_bermuda_01 | 5 файлов, 1.5 МБ | `SM_Grass_grass_meadow_0/1` + `_lod` (пучки из 9 узлов, объединённых в компактный клевер); текстуры `T_grass_bermuda_01_*` |

Изменения исходных моделей (выполняет `Scripts/vegetation/prepare_polyhaven_models.py`, результат в
`SourceArt/Vegetation/Prepared/*.glb` и `Prepared/prepared_manifest.json`):

* узлы-варианты, лежащие в исходнике «в ряд», пере-базируются в собственный ноль и собираются в один
  компактный куст/пятно (см. столбец «Использование»);
* геометрия приводится к glTF +Y-up / метры, основание растения в (0,0,0);
* добавляются вершинные цвета `COLOR_0` (см. контракт в `Docs/STAGE2_GRAPHICS.md`);
* плотные сканы (`shrub_01` 156k/312k тр., `nettle_plant` 31k, `shrub_02` 5–9k) разрежаются
  vertex-clustering decimation (numpy, без внешних библиотек) до 0.65k–9k тр.;
* glTF пишется одним мешем с материалом `Foliage` (без встроенных текстур — Unreal назначает
  `MI_Foliage_shrub_*` / `MI_Grass_*`, которые используют исходные текстуры Poly Haven).

## 2. Poly Haven — скачанные только текстуры (1k JPG, CC0)

| Asset id | Название | Авторы | URL | Карты | Размер | Использование |
|---|---|---|---|---|---|---|
| `bark_brown_02` | Bark Brown 02 | Rob Tuytel | https://polyhaven.com/a/bark_brown_02 | Diffuse, nor_dx, arm, Displacement (используются первые 3) | 2.1 МБ | `MI_Bark_beech`, `MI_Bark_shrub` |
| `pine_bark` | Pine Bark | Dimitrios Savva | https://polyhaven.com/a/pine_bark | Diffuse, nor_dx, arm, Displacement | 3.2 МБ | `MI_Bark_spruce`, `MI_Bark_pine` |
| `bark_willow_02` | Bark Willow 02 | Charlotte Baglioni | https://polyhaven.com/a/bark_willow_02 | Diffuse, nor_dx, arm, Displacement | 3.8 МБ | `MI_Bark_birch` (светлая кора) |
| `fir_tree_01` (только карты) | Fir Tree 01 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/fir_tree_01 | `twig_diff`, `twig_alpha`, `twig_nor_gl`, `twig_arm`, `bark_diff`, `bark_nor_gl`, `bark_arm` | 4.2 МБ | `T_Leaf_Fir_D`, `T_Leaf_Spruce_D` (карты листвы процедурных ели/пихты) |
| `pine_tree_01` (только карты) | Pine Tree 01 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/pine_tree_01 | `twig_diff`, `twig_alpha`, `twig_nor_gl`, `twig_arm`, `bark_diff`, `bark_nor_gl`, `bark_arm` | 4.5 МБ | `T_Leaf_Pine_D` (карты хвои процедурной сосны) |
| `tree_small_02` (только карты) | Tree Small 02 | Rico Cilliers | https://polyhaven.com/a/tree_small_02 | `leaves_diff`, `leaves_alpha`, `leaves_nor_gl`, `leaves_arm` | 1.9 МБ | `T_Leaf_Birch_D` (листья процедурной берёзы) |
| `island_tree_02` (только карты) | Island Tree 02 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/island_tree_02 | `leaves_diff`, `leaves_alpha`, `leaves_nor_gl`, `leaves_arm` | 1.15 МБ | `T_Leaf_Oak_D` (листья процедурного дуба) |
| `jacaranda_tree` (только карты) | Jacaranda Tree | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/jacaranda_tree | `leaves_diff`, `leaves_alpha`, `leaves_nor_gl`, `leaves_arm` | 2.1 МБ | `T_Leaf_Beech_D` (перистые листья процедурного бука) |
| `grass_medium_02` (dry_diff) | Grass Medium 02 | Rico Cilliers | https://polyhaven.com/a/grass_medium_02 | `dry_diff` | 0.16 МБ | `T_grass_medium_02_dry_D` → `MI_Grass_grass_dry` |

### 2.1 Какие модели Poly Haven сознательно НЕ скачивались (и почему)

По данным `https://api.polyhaven.com/info/<id>` и `files/<id>` пакеты деревьев Poly Haven — это
8–17 млн треугольников и 46–960 МБ (только `.bin` 18–208 МБ + 13 текстур), что непригодно для
тысяч HISM-инстансов и бюджета загрузки. Вместо мешей деревьев использованы их компактные
текстурные карты (листья/хвоя/кора) на процедурных glTF Agent 2 (см. раздел 4).

| Asset id | Polycount | Размер glTF 1k | Решение |
|---|---|---|---|
| `fir_tree_01` | 7 853 731 | 487 МБ | меш не качался; взяты только twig/bark карты (4.2 МБ) |
| `pine_tree_01` | 17 427 094 | 958 МБ | меш не качался; взяты только twig/bark карты (4.5 МБ) |
| `island_tree_01` | 3 729 692 | 66 МБ | не качался |
| `island_tree_02` | 1 762 064 | 46 МБ | меш не качался; взяты только leaves-карты (1.15 МБ) |
| `island_tree_03` | 4 760 490 | 85 МБ | не качался |
| `jacaranda_tree` | 312 356 (2.6 млн листьевых вершин, .bin 208 МБ) | 215 МБ | меш не качался; взяты только leaves-карты (2.1 МБ) |
| `tree_small_02` | 4 652 585 | 101 МБ | меш не качался; взяты только leaves-карты (1.9 МБ) |
| `grass_medium_01` | 1 606 633 | 3.1 МБ | не качался (1.6 млн тр. на пучок травы) |

## 3. ambientCG — 1K-JPG материалы (CC0)

Скачивание: `https://ambientcg.com/get?file=<Id>_1K-JPG.zip` (zip распаковывается, zip удаляется).
Информация о материале: `https://ambientcg.com/api/v2/full_json?type=Material&id=<Id>&include=downloadData`.

| Asset id | Название | URL | Взятые карты | Размер | Использование |
|---|---|---|---|---|---|
| `Bark012` | Bark 012 (oak bark, photogrammetry) | https://ambientcg.com/view?id=Bark012 | Color, NormalDX, Roughness, AmbientOcclusion, Displacement | 6.2 МБ | `MI_Bark_oak`; ARM-пакет `T_Bark012_ARM` |
| `Bark014` | Bark 014 (fir bark, photogrammetry) | https://ambientcg.com/view?id=Bark014 | Color, NormalDX, Roughness, AmbientOcclusion, Displacement | 5.4 МБ | `MI_Bark_fir`; ARM-пакет `T_Bark014_ARM` |
| `Wood095` | Wood 095 (light wood) | https://ambientcg.com/view?id=Wood095 | Color, NormalDX, Roughness, Displacement (AO в архиве отсутствует → 255) | 1.8 МБ | `MI_CutWood` (светлая древесина сруба), `MI_VegetationDebris` (щепки); ARM-пакет `T_Wood095_ARM` |

`Displacement`-карты сохранены в `Raw/`, но не импортируются (как и в Stage 1).

---

## 4. Процедурные glTF (собственная разработка, CC0)

`SourceArt/Vegetation/Generated/*.gltf` — результат работы Agent 2
(`Scripts/vegetation/gen_vegetation_meshes.py`, исходники ExoWorld; реальная геометрия: стволы,
ветви, хвоя/листья-карты, трава, топор; glTF +Y-up, метры, вершина/основание в (0,0,0),
`COLOR_0` маски). Использованы в пайплайне Agent 6:

| Ассет(ы) | Что это | Как используется |
|---|---|---|
| `SM_Tree_<key>_0.gltf`, `SM_Tree_<key>_1.gltf` для `key` = spruce, fir, pine, birch, oak, beech | Процедурные деревья (2 варианта на вид) | Импортированы как `SM_Tree_<key>_0/1`; слот `Bark` → `MI_Bark_<key>`, слот `Foliage` → `MI_Foliage_<key>` (наши материалы с ветром и листовыми текстурами Poly Haven) |
| `SM_Tree_<key>_lod.gltf` (6 шт.) | Процедурные низкополигональные LOD | `SM_Tree_<key>_lod` в manifest `low` |
| `SM_Axe.gltf` | Процедурный топор (Handle + AxeHead) | `SM_Axe`; `Handle` → `/Game/Materials/Vegetation/MI_CutWood`, `AxeHead` → `/Game/Materials/MI_iron` (металл Stage 1) |

Процедурные `SM_Shrub_*` и `SM_Grass_*` из `Generated/` в финальный manifest **не входят** — все
кустарники и трава покрыты реальными сканами Poly Haven (`Prepared/*.glb`). Они остаются как
резервный baseline (скрипт импорта поддерживает их назначение без изменений).

## 5. Производные текстуры (сгенерированы из CC0-исходников, CC0)

`SourceArt/Vegetation/Prepared/Textures/` (генерирует `prepare_polyhaven_models.py`):

| Файл | Источник | Метод | Использование |
|---|---|---|---|
| `T_Leaf_Fir_D.png` | Poly Haven `fir_tree_01` twig_diff + twig_alpha | связные компоненты alpha-маски → спрайты хвои; 16 спрайтов случайно масштабированы/повёрнуты и собраны в тайл 1024² RGBA, тонировка (0.86, 0.98, 0.80) | `MI_Foliage_fir` |
| `T_Leaf_Spruce_D.png` | Poly Haven `fir_tree_01` twig_diff + twig_alpha | то же, 19 спрайтов, холодная тонировка (0.56, 0.74, 0.78) | `MI_Foliage_spruce` |
| `T_Leaf_Pine_D.png` | Poly Haven `pine_tree_01` twig_diff + twig_alpha | 18 спрайтов, тонировка (0.92, 0.98, 0.78) | `MI_Foliage_pine` |
| `T_Leaf_Birch_D.png` | Poly Haven `tree_small_02` leaves_diff + leaves_alpha | 26 спрайтов листьев, тонировка (0.98, 1.06, 0.78) | `MI_Foliage_birch` |
| `T_Leaf_Oak_D.png` | Poly Haven `island_tree_02` leaves_diff + leaves_alpha | 34 спрайта, тёмно-зелёная тонировка (0.66, 0.84, 0.56) | `MI_Foliage_oak` |
| `T_Leaf_Beech_D.png` | Poly Haven `jacaranda_tree` leaves_diff + leaves_alpha | 16 спрайтов перистых листьев, тёплая тонировка (0.84, 0.96, 0.60) | `MI_Foliage_beech` |
| `T_Bark012_ARM.png`, `T_Bark014_ARM.png`, `T_Wood095_ARM.png` | ambientCG Bark012/Bark014/Wood095 | упаковка R=AmbientOcclusion, G=Roughness, B=0 (нематалл) | `ARMTex` для `MI_Bark_oak`, `MI_Bark_fir`, `MI_CutWood`, `MI_VegetationDebris` |
| `T_VegFlatNormal.png`, `T_VegWhite.png`, `T_VegArmDefault.png` | сгенерированы (16×16) | плоская нормаль (128,128,255), белый, ARM (AO=1, Rough=0.78, Metal=0) | нормали/ARM для листовых карт и утилитарные |

При импорте в UE (см. `Docs/STAGE2_GRAPHICS.md`): `diff` → sRGB BC; `nor_gl` (OpenGL, Poly Haven) →
TC_NORMALMAP с `flip_green_channel=True`; `nor_dx` (ambientCG/Poly Haven nor_dx) → без flip; `arm` →
линейный DATA; листовые PNG → RGBA (alpha = opacity mask), `compression_no_alpha=False`.

## 6. Звуки (синтез, оригинальные, CC0)

`SourceArt/Vegetation/Audio/S_*.wav` — синтезированы `Scripts/vegetation/synthesize_vegetation_audio.py`
(numpy; никаких сторонних сэмплов: только белый шум, FFT-фильтры, затухающие синусы, огибающие).
Формат: WAV PCM, 44.1 кГц, 16 бит, моно; всего 15 файлов, ~1.43 МБ. Импортируются как
`/Game/Audio/Vegetation/<name>`. Автор — ExoWorld (CC0).

| SoundWave | Длительность | Описание синтеза |
|---|---|---|
| `S_Chop_Wood_1..3` | 0.58–0.66 с | удар топора: короткий клик (полоса 1.8–6.5 кГц), затухающие модовые синусы (база 150–194 Гц ×1/1.58/2.27/3.42), шумовой «чпок» 0.35–1.7 кГц, низкий thud 82 Гц, короткий древесный «звон» |
| `S_Chop_Break_1..2` | 0.62 с | треск/раскол: основной щелчок 0.7–5.2 кГц + 5 запаздывающих splinter-попов, рвущийся шум 250–1200 Гц с АМ 55 Гц, низкий удар |
| `S_TreeCreak_1..2` | 1.72–1.77 с | скрип ствола: импульсная последовательность stick-slip (18–45 Гц) через резонансные полосы 150–800 Гц, две волны огибающей, зернистый шум 0.28–1.9 кГц, тонкий скрип-гармоника |
| `S_TreeFall_1..2` | 1.83–1.90 с | whoosh падения: три перекрывающиеся полосы шума (140–520, 320–1300, 900–3200 Гц) с нарастанием/спадом, флаттер 9–11 Гц, дребезг ветвей (АМ 12–45 Гц), низкий гул 35–110 Гц |
| `S_TreeImpact_1..2` | 1.04–1.09 с | удар ствола о землю: суб-синус 96–108 Гц → 34 Гц (спад 0.16 с), 2-я гармоника, шумовой thud 60–520 Гц, всплеск 0.5–2.6 кГц, 14 затухающих щепок-попов, шелест листвы |
| `S_LeavesRustle_1..2` | 1.60–1.63 с | шелест кроны: три ВЧ-полосы (0.95–6.2 кГц) с зернистой АМ 14–42 Гц и плавной огибающей |
| `S_ShrubBreak_1..2` | 0.46 с | хруст куста: 2–3 сухих высоких щелчка (1.5–6.5 кГц), короткие деревянные «токи» 190–420 Гц, рвущийся шум 0.9–3.8 кГц, встряска листвы |

Манифест: `SourceArt/Vegetation/Audio/audio_manifest.json`. Звуки — «правдоподобные
placeholder»: при желании заменяются любыми CC0-записями без изменения имён ассетов.

---

## 7. Сводка происхождения по игровым видам

| Вид (manifest key) | Геометрия | Текстуры | Тип источника |
|---|---|---|---|
| `spruce`, `fir`, `pine`, `birch`, `oak`, `beech` (деревья, 0..1 + `_lod`) | Agent 2 procedural glTF (`Generated/`) | Poly Haven leaf/twig атласы (собранные карты) + Poly Haven/ambientCG кора | процедурная геометрия + CC0 текстуры |
| `shrub_low`, `shrub_thicket`, `shrub_tall`, `shrub_broad` (0..1 + `_lod`) | **реальные сканы Poly Haven** (`shrub_01..03`, `fern_02`, `nettle_plant`), подготовленные `prepare_polyhaven_models.py` | исходные текстуры Poly Haven (diff / nor_gl→DX / arm) | real Poly Haven |
| `grass_meadow`, `grass_tall`, `grass_dry` (0..1 + `_lod`) | **реальные сканы Poly Haven** (`grass_bermuda_01`, `grass_medium_02`) | исходные текстуры Poly Haven (+ `dry_diff` для сухой травы) | real Poly Haven |
| `SM_Axe` | Agent 2 procedural glTF | ambientCG Wood095 (`MI_CutWood`) + Stage 1 `MI_iron` | процедурная геометрия + CC0 текстуры |

Полные списки файлов, md5 и URL — в `SourceArt/Vegetation/source_manifest.json`,
`Prepared/prepared_manifest.json`, `Audio/audio_manifest.json`.

---

## 8. Fab (Epic Games) — поиск растительных ассетов и почему они не скачаны

По запросу пользователя был выполнен поиск растительных моделей и текстур на **Fab**
(fab.com, магазин Epic Games; Megascans/Quixel переехали на Fab). Найдены подходящие
бесплатные наборы травы и растений (Quixel Megascans / Megaplants):

| Листинг Fab | Что это | Ссылка |
|---|---|---|
| Grass (Quixel Megascans) | 3D-кустики травы, несколько вариантов, PBR | https://www.fab.com/listings/f7aae95d-da2a-4db1-b8dc-71742913f262 |
| Wild Grass (Quixel Megascans) | полевая трава / дикие злаки | https://www.fab.com/listings/1a4cd0a2-cc9d-4ddf-95e1-6334c5cedb84 |
| Lawn Grass (Quixel Megascans) | газонная трава для плотного покрова | https://www.fab.com/listings/f50d1f4a-d91a-41c2-86ad-10c4ffe7f658 |
| Quixel 3D Plants (каталог бесплатных) | кусты, папоротники, цветы, трава | https://quixel.com/megascans/free?category=3D%20plant |

**Почему они не включены в проект автоматически:**
1. Скачивание Fab требует входа в учётную запись Epic Games (Fab Launcher / Epic Games
   Launcher или API-ключ аккаунта); автоматическая загрузка из скриптов пайплайна без
   логина невозможна (страницы листингов отдают только HTML-описание).
2. Лицензия Fab Standard License / Fab EULA не является CC0 (хотя скачивание бесплатное):
   для коммерческого использования есть ограничения и требования к учёту. Ранее
   действовавшее правило Stage 2 — только CC0 (Poly Haven / ambientCG) и собственная
   генерация; поэтому в репозиторий не добавлены ассеты с иной лицензией.
3. Правовой статус и условия каждой карточки может менять правообладатель; для включения
   в проект нужно вручную принять EULA и скачать ассет через лаунчер.

**Рекомендация по ручному подключению (если пользователь хочет именно Fab):**
скачать нужные паки через Fab Launcher, экспортировать StaticMesh/Textures в
`Content/Vegetation/Fab/`, прописать пути в `Content/Vegetation/render_manifest.json`
(`detailed[]`/`low[]` для `grass_*` или `shrub_*`, поле `mesh`) — код
`AExoVegetationWorldActor` / `FExoVegetationRenderLibrary` подхватит их без изменений.
Для газона/почвы можно аналогично заменить текстуры `SourceArt/Textures/turf` (CC0
ambientCG Grass) на Fab-текстуру, обновив `M_ExoMaster` через `Scripts/import_assets.py`.

Вместо Fab в текущей сборке используются: **Poly Haven** (кусты, часть текстур травы),
**ambientCG** (почва/камень/металлы + fallback turf-сет `Grass001`) — всё CC0,
плюс процедурные меши травы/деревьев (`Scripts/vegetation/gen_vegetation_meshes.py`).

---

## 9. Frostscape (CropCraft Studios) — лицензированный пользователем пак, основной источник Stage 2.5

Пользователь приобрёл пак **Frostscape** (CropCraft Studios, Fab, платный) и установил его в проект:
`Content/Frostscape/` (188 файлов, ~969 МБ; 32 меша, 61 материал, 75 текстур 4K, `MPC_GlobalWind`,
`MPC_Season`, документация: https://www.cropcraftstudios.com/frostscape). Пак не распространяется
под CC0 — это **платный ассет, принадлежащий пользователю**; он используется только внутри этого
проекта, в репозиторий/дистрибутив выкладывать его файлы нельзя. Папка `Content/Frostscape/`
не изменяется пайплайном ExoWorld (read-only).

Что и как используется (манифест `/Game/Vegetation/render_manifest.json`):

| Наши виды | Ассеты Frostscape | Примечание |
|---|---|---|
| `spruce` | `SM_Hemlock_E` (×1.081), `SM_Hemlock_B` (×1.191) | Nanite, родные материалы Leaves/Bark/Snow (Pivot Painter 2.0 ветер) |
| `fir` | `SM_Hemlock_A` (×0.921), `SM_Hemlock_C` (×1.187) | то же |
| `pine` | `SM_Hemlock_F` (×1.029), `SM_Hemlock_D` (×2.239) | молодой Hemlock_D увеличен до масштаба сосны |
| `shrub_low` | `SM_Fern_A` (×1.130), `SM_Fern_B` (×1.061); low `SM_Fern_C` (×1.233) | папоротники |
| `shrub_thicket` | `SM_Bush_A` (×0.618), `SM_Bush_C` (×0.637) | кусты |
| `shrub_tall` | `SM_Bush_B` (×1.078), `SM_Bush_D` (×0.940) | кусты |
| `shrub_broad` | `SM_Bush_D` (×0.637), `SM_Bush_C` (×0.706) | кусты |
| `grass_meadow` | `SM_Grass_A` (×1.677); low `SM_Grass_B` (×2.16) | родные `MI_Grass_A/B` |
| `grass_tall` | `SM_Grass_A` (×2.40) | масштаб до 69 см |
| `grass_dry` | `SM_Grass_B` (×3.092) | сухая трава |
| слой turf в `M_ExoMaster` | `T_GroundGrass_Basecolor`, `T_GroundGrass_Normal`, `T_GroundGrass_ORM` (4K) | ORM: R=AO, G=Roughness; fallback — ambientCG `Grass001` |

- `scale` в манифесте — коэффициент к масштабу инстанса (нормализация высоты исходного меша к
  номинальной высоте вида); ground_offset = 0 (база мешей Frostscape в Z=0).
- Ветер Frostscape (Pivot Painter 2.0) получает `UExoWindSubsystem`: он дополнительно пишет
  `MPC_GlobalWind` (`Wind Direction`, `Wind Strength`, `Wind Speed`, `Wind Noise`, `Wind Tiling`)
  и обнуляет `MPC_Season.WinterAmount` (снег выключен).
- Лиственные породы (`birch`, `oak`, `beech`) в Frostscape отсутствуют (пак про хвойный
  Western Hemlock лес) — для них остаются процедурные glTF `Generated/SM_Tree_*` (уже с густыми
  кронами и полноценным LOD) и наши материалы; для `grass_*`/`shrub_*` процедурные/CC0-ассеты
  остаются fallback'ом при отсутствии пака.
- Родные материалы Frostscape (Leaves/Bark/Snow, `M_Foliage`, `M_Snow` и т.д.) используются как есть;
  материалы для наших процедурных деревьев/кустов/травы (`M_ExoTreeBark`, `M_ExoTreeFoliage`,
  `M_ExoGrass`) модернизированы отдельно (Two-Sided Foliage + subsurface, per-instance вариация,
  height-рельеф; см. `Docs/STAGE2_GRAPHICS.md` §12).
