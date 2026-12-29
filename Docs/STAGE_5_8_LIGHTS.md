# Stage 5.8 — LIGHTS: инструмент «Фонарик» + блоки света «Лампа» и «Прожектор» (Agent LIGHTS)

User request (RU): «Добавь так же инструмент фонарик и блоки света (Лампа, прожектор для обеих сеток). Инструмент фонарик не потребляет энергии, а вот блоки потребляют энергию как в реальной жизни».

Итог: добавлен ручной инструмент **«Фонарик» / Flashlight** (светит от камеры игрока, **не потребляет энергию** ни из сети базы, ни из аккумуляторов/инвентаря) и два блока света **«Лампа» / Lamp** (60 Вт, тёплый всенаправленный свет) и **«Прожектор» / Spotlight** (400 Вт, узкий луч вдоль передней грани +X). Блоки есть на обеих сетках (Big 100 см и Small 25 см), питаются от энергосети постройки (солнце / ветер / аккумуляторы), при нехватке мощности тускнеют пропорционально, при 0 Вт — гаснут, отключаются переключателем в панели управления.

---

## 1. Файлы (владелец / изменения)

| Файл | Что сделано |
|---|---|
| `Source/ExoWorld/Construction/ExoStructureLights.h/.cpp` | **новые**: константы, чистые helper-функции (`PowerFraction`, `SelectActiveLights`, геометрия блока, политика теней), `UExoStructureLightsSubsystem` (пул динамических источников света + glow-оверлей), `ExoLights::SelfTests` |
| `Source/ExoWorld/Character/ExoFlashlight.h/.cpp` | **новые**: `UExoFlashlightSubsystem` (один `USpotLightComponent` на камере локального игрока), state machine вкл/выкл, `ExoFlash::SelfTests` |
| `Source/ExoWorld/Construction/ExoConstructionTypes.h` | +1 значение enum в конец: `EExoBlockFamily::Light` |
| `Source/ExoWorld/Construction/ExoBlockRegistry.cpp` | +2 блока (`lamp`, `spotlight`), обновлены счётчики/правила selftest’ов (41 → 43 блока) |
| `Source/ExoWorld/Construction/ExoPowerNetwork.cpp` | учёт света в `TickStructure`: свет всегда запрашивает `PowerUseW`, получает остаток мощности пропорционально (после машин и колёс/гусениц) |
| `Source/ExoWorld/Stage4/ExoItemRegistry.cpp` | +предмет `flashlight`, +рецепт `flashlight` (верстак игрока), счётчики selftest’ов (55 → 56 предметов, 13 → 14 рецептов) |
| `Source/ExoWorld/UI/ExoUIStyle.cpp` | +3 векторных глифа: `block_lamp`, `block_spotlight`, `flashlight` |
| `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` | подключены `lights` и `flashlight` наборы; обновлены счётчики данных (43 блока, 56 предметов, 14 рецептов, Energy 6) |
| `Scripts/construction/gen_light_assets.py` | **новый**: генерация glTF (`SM_Con_lamp`, `SM_Con_spotlight`, `SM_Con_light_glow`, `SM_Con_flashlight`) + `manifest_light.json` |
| `Scripts/construction/import_light_assets.py` | **новый**: материалы `M_Con_LightEmissive`, `MI_Con_LampGlow`, `MI_Con_SpotGlow` + импорт 4 мешей в `/Game/Construction/{Materials,Meshes}` |
| `Content/Construction/Materials/M_Con_LightEmissive`, `MI_Con_LampGlow`, `MI_Con_SpotGlow`; `Content/Construction/Meshes/SM_Con_lamp`, `SM_Con_spotlight`, `SM_Con_light_glow`, `SM_Con_flashlight`; `SourceArt/Construction/Generated/SM_Con_{lamp,spotlight,light_glow,flashlight}.gltf`, `manifest_light.json`, `light_import_report.json` | сгенерированные ассеты |
| `Docs/STAGE_5_8_LIGHTS.md` | этот документ |

Не редактировались: `Construction/ExoStructureActor.*`, `Character/ExoPlayerCharacter.*`, `ExoPlayerController.*`, `Stage4/ExoInteraction.*`, `UI/SExo*.cpp`, `Construction/ExoBaseSummary.cpp`, `Construction/ExoIndustry.*`/`ExoIndustryRegistry.*` (рецепт фонарика сделан рецептом верстака игрока в `ExoItemRegistry.cpp`, чтобы не менять таблицу станков и её счётчики).

---

## 2. Предмет и рецепт

| | Значение |
|---|---|
| Id | `flashlight` |
| Названия | «Фонарик» / «Flashlight» |
| Категория | `Tool` (авто-привязка к хотбару, как у остальных инструментов), стек 1, масса 0.4 кг, tier 1 |
| Иконка | `flashlight` (новый глиф в `ExoUIStyle.cpp`) |
| Модель в руках | `WorldMeshPath = /Game/Construction/Meshes/SM_Con_flashlight.SM_Con_flashlight` (data-driven viewmodel: `BuildItemDesc` → ветка «WorldMeshPath», `SmallItem`, масштаб до 12 см) |
| Рецепт (верстак игрока, категория «Инструменты») | **Стекло ×1 + Провод ×2 + Энергоячейка ×1 → Фонарик ×1** |
| Энергия | **0 Вт.** Фонарик не является блоком, не входит в энергосеть/списки потребителей, не имеет машинного рецепта, не тратит заряд энергоячейки/аккумулятора. В описании прямо указано «не расходует энергию базы». |

Цепочка крафта: песок → кремний (refiner) → стекло (assembler) + провода (assembler) + энергоячейка (advanced assembler) → фонарик.

---

## 3. Блоки света

Оба блока — физические устройства **1 м** на обеих сетках (как солнечная панель/аккумулятор/кресло): Big-сетка `1×1×1` ячейка (100 см), Small-сетка `4×4×4` ячейки (25 см × 4 = 100 см), масштаб меша 1 (правило `ExoConVisuals::MeshScaleForDef`: семейство `Light` не входит в construction-семейства). Меши авторские, 100 см, pivot в углу ячейки, +X — «перёд» (направление луча прожектора); поворот блока (`LocalRot`) учитывается и мешем (ISM), и подсистемой света (`ExoLights::BlockWorldTransform`).

| | **Лампа** `lamp` | **Прожектор** `spotlight` |
|---|---|---|
| Названия | «Лампа» / «Lamp» | «Прожектор» / «Spotlight» |
| Семейство / категория | `EExoBlockFamily::Light` / `EExoBlockCategory::Energy` («Энергия») | то же |
| Ячейки Big / Small | 1×1×1 / 4×4×4 (1 м) | 1×1×1 / 4×4×4 (1 м) |
| Флаги | `bFunctional`, `bConductive`, `bConsumesPower`, не генератор/не хранилище, без слотов и портов | то же |
| **Потребление** | **60 Вт** (`PowerUseW = ExoLights::LampPowerW`) постоянно, пока блок достроен, включён и есть питание | **400 Вт** (`ExoLights::SpotlightPowerW`) |
| Стоимость Big (100 см) | стекло 2 + металлическая пластина 2 + провод 2 + микросхема 1 | стекло 2 + металлическая пластина 3 + провод 2 + микросхема 1 + металлическая решётка 1 |
| Стоимость Small (25 см сетка) | стекло 1 + металлическая пластина 1 + провод 1 + микросхема 1 | стекло 1 + металлическая пластина 2 + провод 1 + микросхема 1 |
| Масса / объём | 18 кг / 1 000 000 см³ | 32 кг / 1 000 000 см³ |
| Меш | `SM_Con_lamp` (88×88×31 см, поточной светильник в верхней части ячейки: поддон, рамка, тёплый диффузор, защитные рёбра) | `SM_Con_spotlight` (85×60×78 см: основание, П-образная вилка, pivots, корпус с рёбрами, багет, линза +X) |
| Иконка | `block_lamp` | `block_spotlight` |
| Свет | `UPointLightComponent`, тёплый ~2900 K (1.0, 0.745, 0.47), **450 кд**, радиус **900 см**, источник r=16 см, без теней | `USpotLightComponent`, холодный ~5400 K (1.0, 0.95, 0.86), **9000 кд**, радиус **3500 см**, конус **14° внутренний / 30° внешний**, луч вдоль локального +X блока, тени на High/Ultra |
| Позиция источника (локально, см) | (50, 50, 60) под диффузором | (90, 50, 53) перед линзой |
| Glow-оверлей (эллипсоид, полуоси см) | центр (50, 50, 70.5), (36, 36, 5) — светящийся диффузор | центр (85, 50, 53), (4, 16.5, 15.5) — светящаяся линза |

### Как блоки потребляют энергию (как в реальной жизни)

* Потребление идёт через существующую серверную модель `ExoPower::TickStructure` (10 Гц, `ExoConstructionSubsystem::SimTick`). В цикле сброса для блоков семейства `Light` выставляется `bRequestPower = IsComplete() && bEnabled`; в шаге 3a спрос = `Def.PowerUseW` (60 / 400 Вт) — как у станков.
* Приоритеты внутри компонента сети:
  1. **Машины** (refiner 40, assembler 60, assembler_advanced 120 Вт) — как раньше, all-or-nothing, в порядке индексов блоков (шаг 3c).
  2. **Колёса/гусеницы** — частичное питание, пропорционально спросу (шаг 3c-bis, Stage 5.6).
  3. **Свет** (шаг 3c-ter, новый): остаток мощности `Remaining` делится между всеми необслуженными лампами/прожекторами **пропорционально их номиналу**: `P_i = Share * Demand_i / ΣDemand`. `InPowerW = P_i` (0…PowerUseW), `bPowered = (P_i ≈ Demand_i)`.
* Доли мощности: `PowerFraction = clamp(InPowerW / PowerUseW, 0, 1)` (`ExoLights::PowerFraction`). Яркость = `MaxCd * fraction`; яркость glow-оверлея = `34 * fraction`.
* **Аккумуляторы**: дефицит (`DemandTotal − AvailGen`, где `DemandTotal` уже включает свет) покрывается разрядом батарей (Auto/DischargeOnly) в пределах `MaxDischargeW` и запаса `ChargeWh`; разряд списывается только на реально потреблённую энергию (`ActualUse − AvailGen`), так что при нехватке мощности батареи разряжаются ровно на выданную свету мощность. Пример: малый аккумулятор (80 Вт макс. разряд) + прожектор 400 Вт → прожектор получает 80 Вт (20 % яркости), батарея разряжается на 80 Вт.
* **Излишек**: приёмники получают полный номинал, остаток заряжает батареи (как раньше).
* **Недостроенный блок** (Progress < 100) не входит в компонент сети, не запрашивает мощность, `InPowerW = 0`.
* **Выключенный блок** (`bEnabled = false`, переключатель в панели управления `[F]` → «Управление» → блок можно выбрать как функциональное устройство `DeviceKind 7`) → `bRequestPower = false`, 0 Вт, свет погашен (источник и glow выключены).
* Итоговые `TotalUseW`, `BalanceW`, `StoredWh` структуры и панели базы включают свет автоматически (они считаются из `InPowerW`).

### Репликация на клиентов

`InPowerW`, `bPowered`, `bEnabled`, `Progress` уже входят в JSON-снимок `StructureSync` (`ExoConstructionPersistence.cpp`), который рассылается сразу при изменениях и каждые 0.5 с для структур с функциональными блоками (свет — `bFunctional`, значит попадает в рассылку). Клиентская подсистема света читает те же `FExoStructure::Blocks` из `UExoConstructionSubsystem::Get(World)->GetStructures()` и вычисляет ту же `PowerFraction`. Отдельных RPC не добавлено.

### Отрисовка: пул динамических источников (`UExoStructureLightsSubsystem`)

* Сабсистема мира (`UTickableWorldSubsystem`, только `Game`/`PIE`, на `NM_DedicatedServer` не работает). Локальна для каждого машины/клиента, ничего не репликует.
* **Скан кандидатов 5 Гц** (`Exo.Light.Blocks*`): перебор всех структур (`GetStructures`), для каждого полного и включённого блока семейства `Light` — кандидат `{StructureId, BlockIndex, DefId, bSpotlight, PowerFraction, WorldPos}`. Позиция берётся из трансформа актёра структуры (`AExoStructureActor::GetActorTransform()` — интерполированное движение динамических структур), иначе из снимка `OriginCm/Rotation`.
* **Выбор** (`ExoLights::SelectActiveLights`, чистая функция): только запитанные кандидаты (`PowerFraction > 0`) в радиусе `Exo.Light.BlocksMaxDistanceCm` (6500 см) от камеры локального игрока, сортировка по расстоянию (ничьи — меньший StructureId, затем BlockIndex), берутся первые `Exo.Light.BlocksMaxActive` (12, жёсткий предел 32).
* **Пул**: один служебный актёр `PoolActor` (спавнится лениво), на каждый слот — `UPointLightComponent` (лампа), `USpotLightComponent` (прожектор) и `UStaticMeshComponent` glow-сферы (`SM_Con_light_glow` с `UMaterialInstanceDynamic` от `M_Con_LightEmissive`). Слоты создаются по мере надобности (0…N). Неактивные слоты скрыты (`SetVisibility(false)`, интенсивность 0).
* **Каждый кадр** для активных слотов пересчитывается мировой трансформ от актёра структуры (свет едет вместе с движущимися/плавающими постройками и поворачивается вместе с ней). Яркость/тени/видимость меняются только при изменении состояния (на 5 Гц).
* **Эмиссия линзы**: статический материал линзы в меше (`MI_Con_LampGlow` / `MI_Con_SpotGlow`, `EmissiveStrength = 0.8`) — «тусклая/выключенная» линза. Яркое свечение даёт только glow-оверлей из пула (только для запитанных и попавших в пул светильников). Поэтому обесточенная лампа/прожектор выглядят потухшими; у далёкого (> 6.5 м или за пределами 12 ближайших) запитанного светильника линза остаётся тусклой, а источник света не создаётся (осознанный компромисс производительности).
* **Тени**: лампы (point light) — никогда (6 теневых карт на источник); прожекторы — `CastShadows = true` только на пресетах High/Ultra (`Exo.Light.StructureShadows = -1` авто; 0 — выкл; 1 — вкл). На Medium/Low прожекторы без теней.
* **Стоимость**: ≤ 12 активных источников (≤ 12 point/spot + 12 крошечных emissive-мешей без теней) на самом высоком пресете; на High/Ultra ≤ 12 теневых spot-источников (обычно 1–4). Скан структур 5 Гц — O(блоков); пер-кадровая работа — O(активных слотов). При отсутствии запитанных светильников — только скан 5 Гц.
* **Cvars**: `Exo.Light.Blocks` (1), `Exo.Light.BlocksMaxActive` (12), `Exo.Light.BlocksMaxDistanceCm` (6500), `Exo.Light.StructureShadows` (-1), `Exo.Light.LampIntensityCd` (450), `Exo.Light.LampRadiusCm` (900), `Exo.Light.SpotIntensityCd` (9000), `Exo.Light.SpotRadiusCm` (3500), `Exo.Light.SpotInnerDeg` (14), `Exo.Light.SpotOuterDeg` (30), `Exo.Light.BlocksDebug` (0/1 — лог состояния пула при каждом обновлении).

---

## 4. Фонарик (инструмент)

* **Файлы**: `Character/ExoFlashlight.h/.cpp`, `UExoFlashlightSubsystem : UTickableWorldSubsystem` (только `Game`/`PIE`, не на dedicated-сервере, только локальный игрок).
* **Поведение** (`ExoFlash::NextOnState`): при выборе фонарика в хотбаре (он в руке) фонарик **автоматически включается**; **[T]** переключает ВКЛ/ВЫКЛ, пока фонарик в руке (клавиша `T` свободна: `L` — встроенный налобный фонарь персонажа, `R` — режим топора, `Q` — смена инструмента, `F` — взаимодействие; `WasInputKeyJustPressed` опрашивается на локальном `AExoPlayerController`, файлы контроллера/персонажа не менялись); при выборе любого другого предмета/пустого слота фонарик **выключается** (и снова включится при повторном выборе). В состоянии «мёртв» свет не горит.
* **Свет**: один `USpotLightComponent` (`ExoFlashlightLight`), создаётся лениво и прикрепляется к `AExoPlayerCharacter::GetCamera()` (смещение в системе камеры (26, 13, −11) см — правая рука чуть ниже глаза; луч строго по направлению взгляда), `Candelas`, **14000 кд**, радиус **4500 см**, конус **12° / 26°**, цвет (1.0, 0.96, 0.88), source radius 3 см, volumetric scattering 0.25, specular 0.9.
* **Тени**: `Exo.Light.FlashlightShadows = -1` авто — включены на Medium/High/Ultra, выключены на Low (0 — всегда выкл, 1 — всегда вкл). Один потенциально теневой spot-источник.
* **Энергия**: **не потребляется**. Фонарик не блок, не входит в `ExoPower`, не имеет `PowerUseW`, не тратит энергоячейку/заряд; аккумуляторы базы не разряжаются. В `ExoLights::SelfTests` и `ExoFlash::SelfTests` это проверяется (нет def-блока, нет машинного рецепта, описание содержит «не расходует энергию»).
* **Viewmodel**: ручной меш `SM_Con_flashlight` (~25×9×9 см, резиновая рукоять, алюминиевый корпус, раструб, линза, кнопка, клипса) подключается штатно через `FExoItemDef::WorldMeshPath` (data-driven ветка `BuildItemDesc` → `EExoHeldStyle::SmallItem`, авто-масштаб до 12 см, `SwingScale 0.25`), без правок `ExoCharacterVisuals.*`.
* **Cvars**: `Exo.Light.Flashlight` (1), `Exo.Light.FlashlightShadows` (-1), `Exo.Light.FlashlightIntensityCd` (14000), `Exo.Light.FlashlightRadiusCm` (4500).
* **QA/скрипты**: `UExoFlashlightSubsystem::Get(World)` → `IsFlashlightEquipped()`, `IsFlashlightOn()`, `ToggleFlashlight()`, `GetLightComponent()`.

---

## 5. Ассеты (генерация и импорт)

```
python Scripts/construction/gen_light_assets.py
UnrealEditor-Cmd.exe ExoWorld.uproject -run=pythonscript -script=Scripts/construction/import_light_assets.py -AllowCommandletRendering -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput
```

* `gen_light_assets.py` переиспользует примитивы `gen_construction_assets.py` (`Builder`, `abox`, `cyl`, `build_gltf`, `validate_gltf`); пишет glTF в `SourceArt/Construction/Generated/` и `manifest_light.json` (общие `manifest_generated.json` / `manifest_glass.json` не затрагиваются). Проверяются границы каждого меша.
* `import_light_assets.py` (по образцу `import_glass_assets.py`):
  * `M_Con_LightEmissive` — opaque-мастер: `BaseColor` (vector), `Roughness` (scalar, 0.28), `Metallic 0`, `Specular 0.6`, `Emissive = EmissiveColor * EmissiveStrength` (vector × scalar → Emissive Color). Компиляция: 147 vertex / 196 pixel инструкций, 0 ошибок.
  * `MI_Con_LampGlow` (тёплый: EmissiveColor (1.0, 0.72, 0.42) × 0.8) и `MI_Con_SpotGlow` (холодный: (1.0, 0.94, 0.84) × 0.8) — статические «тусклые» материалы линз в мешах.
  * Меши (`/Game/Construction/Meshes`, Nanite off, box collision, материалы по слотам: MetalDark/MetalPanel/MetalLight/MetalOrange/DeviceMetal/Rubber → существующие `MI_Con_*`; LampGlow/SpotGlow → новые MI):
    * `SM_Con_lamp` — 688 тр., 5 слотов;
    * `SM_Con_spotlight` — 1024 тр., 4 слота;
    * `SM_Con_light_glow` — 168 тр., UV-сфера r=50 см в центре (масштабируется под оверлей);
    * `SM_Con_flashlight` — 672 тр., 6 слотов.
  * Отчёт: `SourceArt/Construction/light_import_report.json` (`ok=true`, 4 меша, 0 ошибок; все меши имеют по 1 box collision).
* `/Game/Construction` в `DirectoriesToAlwaysCook` (`Config/DefaultGame.ini`), поэтому новые ассеты попадут в следующую сборку игры без правок конфига.

---

## 6. Selftests

Подключены в `Tests/ExoSelfTestCommandlet.cpp`: `RunAgentSuite("lights", &ExoLights::SelfTests)` и `RunAgentSuite("flashlight", &ExoFlash::SelfTests)`.

* **`Lights` (15 проверок, все PASS)**:
  * def-блоки `lamp` (60 Вт) и `spotlight` (400 Вт): семейство `Light`, категория `Energy`, 1×1×1 / 4×4×4, флаги, меши, иконки, стоимость Big/Small, масса/объём;
  * предмет `flashlight` (RU/EN, Tool, стек 1, 0.4 кг, иконка, viewmodel-меш, `[T]` и «не расходует энергию»), рецепт стекло 1 + провод 2 + энергоячейка 1, отсутствие блока/машинного рецепта/потребителя;
  * `PowerFraction` (0, номинал, половина, перегруз, отрицательные, NaN), кривые яркости (450/9000 кд × доля, glow 34 × доля), политика теней;
  * геометрия: размер ячейки 100/25 см, `BlockWorldTransform` (Big/Small, yaw 90 структуры), смещения источника/луча;
  * выбор пула: неподключённые пропускаются, > 6500 см отсекаются, порядок «ближайшие первые» с детерминированными ничьими, лимит 12 из 20;
  * энергоучёт через реальный `ExoPower::TickStructure`: солнце 500 Вт (490 Вт после потерь) + лампа 60 + прожектор 400 → полное питание, `TotalUseW = 460`; лампа + 2 прожектора (860 Вт) на 490 Вт → равная доля 490/860 ≈ 0.5698 у всех, сумма 490 Вт, `bPowered=false`; батарея 100 Вт·ч → лампа 60 Вт, разряд 60 Вт, `StoredWh −= 60/3600`; малый аккумулятор (80 Вт) + прожектор 400 Вт → 80 Вт, доля 0.20; недостроенная лампа (50 %) — 0 Вт, соседняя полная — 60 Вт; выключенная лампа — 0 Вт (устаревший запрос сбрасывается); приоритет: refiner 40 Вт первым, остаток 450 Вт делится между лампой и прожектором (58.7 / 391.3 Вт); без генерации/батарей — 0 Вт, яркость 0;
  * `DescribePoolState`.
* **`Flashlight` (5 проверок, все PASS)**: state machine вкл/выкл (авто-вкл при выборе, `[T]`, выключение при смене предмета, повторное включение), интенсивность 14000 кд / 0, политика теней (авто Medium+), предмет не блок/не потребитель, клавиша `T`.

Результат прогона (headless, `UnrealEditor-Cmd.exe ... -run=ExoSelfTest`): **747 проверок, 11 падений — все в чужих незавершённых строках** (Stage 5.6/5.8 vehicle — правит VEH-TRACK; `Cine: backdrop day` — другой агент). Все строки `Stage 5 lights` (15/15), `Stage 5 flashlight` (5/5), `blocks` (43 блока), `power`, `industry`, `itemnet`, `crafting`, Stage 4 core item/recipe — зелёные.

---

## 7. Не проверено в рантайме / ограничения

* **Визуальная яркость, ночной вид, дальность и производительность** в реальной игре не проверены (нельзя запускать оконный редактор/игру — пользователь играет в упакованную сборку). Значения 450 кд / 9000 кд / 14000 кд и радиусы подобраны по аналогии со встроенным налобным фонарём персонажа (7000 кд, 3200 см, 22°/46°); при необходимости крутятся cvar’ами `Exo.Light.*` без пересборки. Оценка стоимости: ≤ 12 динамических источников, из них ≤ 12 теневых spot на High/Ultra; рекомендуется проверить FPS в большой базе с 12+ прожекторами.
* **Пул в больших базах**: при > 12 запитанных светильниках в радиусе 6.5 м светятся только 12 ближайших к камере; остальные выглядят потухшими (линза тусклая, источника нет) до приближения. При удалении > 6.5 м светильники гаснут.
* **Клиентская синхронизация мощности**: свет на клиентах обновляется из `StructureSync` (2 Гц, при изменениях — сразу), поэтому переключение/изменение питания на клиенте видно с задержкой до ~0.5 с; сервер (хост) обновляет свет мгновенно.
* **Линза вне пула**: у запитанного, но не попавшего в пул светильника (далёкий или 13-й+) статическая линза остаётся тусклой (эмиссия 0.8), яркое свечение даёт только glow-оверлей из пула. Неподключённый блок выглядит потухшим корректно.
* **Фонарик в мультиплеере**: световой компонент локален для каждого игрока (другие игроки не видят конус света; сам предмет и его наличие в хотбаре реплицируются как обычный инвентарь). Для кооператива при желании можно добавить реплицируемый «включён»-флаг и лёгкий spot на удалённых персонажах.
* **Viewmodel фонарика**: используется общая data-driven ветка `SmallItem` (авто-масштаб до 12 см, `SwingScale 0.25`), без специальной хватки, как у топора/кирки; в игре внешний вид в руках не проверялся.
* **UI**: в панели управления базы блоки света попадают в общую категорию «Устройства» (`SExoBasePanel.cpp`, `FamilyLabel` по умолчанию — не мой файл); в панели управления блоком (`SExoControlPanel.cpp`) они показываются как «типовое функциональное устройство» с переключателем ВКЛ/ВЫКЛ; отдельного поля «текущая мощность лампы, Вт» в панели нет (видно в общем балансе `TotalUseW`). Иконки `block_lamp`, `block_spotlight`, `flashlight` нарисованы векторными глифами (атлас не расширялся).
* **Упакованная сборка**: пользователь сейчас играет в ранее упакованную `ExoWorld.exe` — новые предметы/блоки/ассеты появятся только после пересборки/приготовления контента (я сборку игры не запускал).
