# TREE_CUTTING — топор, повреждения, падение и поваленные деревья (Stage 2)

Документ описывает реализацию Agent 4: `Vegetation/ExoTreeActor.*`, `Vegetation/ExoVegetationEffects.*`,
интеграцию топора в `Character/ExoPlayerCharacter.*`, `Character/ExoPlayerController.*`,
`Character/ExoHUD.*`. Контракты `UVegetationSubsystem`, `AExoWorldManager`, типы событий
(`Networking/ExoVegEvents.h`) принадлежат интегратору/Agent 7; здесь описано только их использование.

## 1. Файлы

| Файл | Назначение |
|---|---|
| `Source/ExoWorld/Vegetation/ExoTreeActor.h/.cpp` | `AExoTreeActor`: повреждённое стоящее / падающее / поваленное дерево. Процедурные выемки (notch), визуал, кинематическое падение, коллизия, колбэк `OnSettled`. |
| `Source/ExoWorld/Vegetation/ExoVegetationEffects.h/.cpp` | `UExoVegetationEffectsComponent` (пул щепок/листвы на ISM, кинематическая баллистика) и `ExoVegAudio` (тихая загрузка звуков `/Game/Audio/Vegetation/*`, пространственное воспроизведение). |
| `Source/ExoWorld/Character/ExoPlayerCharacter.h/.cpp` | Режим топора (по умолчанию), R / Q / ЛКМ, свинг 0.52 с, попадание на 0.24 с, трассировка цели, локальные щепки/звук для кустов. Горный режим Stage 1 сохранён без изменений. |
| `Source/ExoWorld/Character/ExoPlayerController.h/.cpp` | RPC `Server_RequestAxeHit`, `Server_RequestVegSync`, `Client_ReceiveVegEventBatch`, `Client_ReceiveVegSyncInfo`; `RequestAxeHit`; veg-sync после терраин-синка; `ExoWind`, `ExoVegDensity`, `ExoFellNearest`, `ExoVegInfo`, `ExoAxeTest`; `EExoDebugView::Vegetation`. |
| `Source/ExoWorld/Character/ExoHUD.h/.cpp` | Режим AXE/MINER, прицел/HP-бар цели топора, ветер, статистика растительности, veg-net, меню/подсказки, debug-оверлей `Vegetation` (8). |
| `TREE_CUTTING.md` | Этот документ. |

UE 5.9, C++20. Новые модули/ассеты не требуются: всё на `Engine`, `ProceduralMeshComponent` (уже в
`ExoWorld.Build.cs`), `InputCore`. Все ассеты `/Game/...` опциональны — при отсутствии используются
движковые заглушки, предупреждений в лог не пишется (`LOAD_NoWarn | LOAD_Quiet`).

## 2. Поток рубки (кто что делает)

```
(локальный игрок, режим AXE)
  LMB press ──► StartAxeSwing()  (если не в меню, не заморожен, cooldown == 0)
  Tick UpdateAxe():
    1) каждый кадр: Veg->TraceAxeTarget(CameraLoc, CameraFwd, 300, AxeTarget)      -> прицел/HUD
    2) t >= 0.24 c: свежий TraceAxeTarget(...)                                     -> PerformAxeHit()
    3) PC->RequestAxeHit(Id, Kind, HitPoint, CameraFwd, 25, Seed)
         authority (host/standalone): Manager->AuthoritativeAxeHit(..., this)
         remote client:               Server_RequestAxeHit(...) ──► Manager->AuthoritativeAxeHit(..., this)
    4) t >= 0.52 c: свинг завершён, cooldown 0.12 c; пока LMB удерживается — следующий свинг

(сервер, AExoWorldManager / UVegetationSubsystem)
  AuthoritativeAxeHit: rate-limit 0.12 c на игрока, |Eye - HitPoint| <= 480 см, Damage = clamp(1..60)
    -> Veg->AuthoritativeAxeHit(Id, Kind, HitPoint, Dir, Damage, Seed)
         Health' = max(0, Health - Damage * AxeDamageScale)
         дерево, Health' > 0: Mod.DamageStage, событие Damage, SyncTreeActor(play=true) -> AExoTreeActor
         дерево, Health' = 0: Fell (FallYaw = yaw(HitDir)+wobble, Cause=Chopped) -> SyncTreeActor -> BeginFalling
         куст:  событие Damage или ShrubRemoved (визуал HISM снимается субсистемой)
    -> события уходят в SubmitVegetationEvents -> лог/персист/рассылка

(все клиенты, включая хост)
  Client_ReceiveVegEventBatch -> Manager->ApplyClientVegBatch -> Veg->ApplyClientVegEvents
    Damage  -> AExoTreeActor::ApplyDamageVisual(...): выемка, щепки, звук
    Fell    -> AExoTreeActor::BeginFalling(...) (новая/существующая ветка) -> детерминированное падение
    Settled -> AExoTreeActor::SnapFelled(...) (финальная трансформация + коллизия)
    ShrubRemoved -> HISM куст удаляется субсистемой (локальные щепки/звук — у атакующего)
```

Хост применяет повреждение локально в `AuthoritativeAxeHit` (через `SyncTreeActor(play=true)`) и не
отправляет события сам себе; удалённые клиенты получают их батчами. Локальный свинг проигрывается
всегда, даже при промахе.

### Ввод

| Клавиша | Действие |
|---|---|
| `R` | `BindKey(EKeys::R, IE_Pressed, ToggleAxeMode)` — переключение AXE ⇄ MINER (в меню/консоли игнорируется: `CanProcessInput()`, консоль забирает ввод себе). Тост «Mode: AXE/MINER». |
| ЛКМ (AXE) | `bAxeHeld=true`, немедленный `StartAxeSwing()`; удержание — серия свингов. На отпускание `bAxeHeld=false`. |
| ЛКМ (MINER) | Прежнее поведение Stage 1 (заряд `MiningProgress`). |
| `Q` | Если активен AXE — `SetAxeMode(false)`, затем `CycleTool()`. В MINER — просто следующий инструмент. |
| `ExoTool N` | `SetToolIndex(N)` — также выводит из AXE в MINER. |

Переключение режима сбрасывает чужое состояние: при входе в AXE — `bMiningHeld=false`, `ResetMiningState(false)`;
при выходе — отмена свинга (поздний удар не отправится), `AxeTarget` очищается. `UpdateWorldReadiness` (заморозка),
`PerformRespawn`, `NotifyTeleported` сбрасывают и axe-состояние (`ResetAxeState`). В режиме AXE геттеры горного
режима (`GetMiningProgress`, `IsMining`, `IsMiningHeld`, `IsMiningReady`, `HasMiningTarget`, `IsTargetMineable`,
`GetMiningTarget*`) возвращают «нет горного таргета/0».

### Тюнинг (EditAnywhere, `Category="ExoWorld|Axe"`)

| Параметр | Значение | Комментарий |
|---|---|---|
| `AxeReachCm` | 300 см | дальность `TraceAxeTarget` от камеры |
| `AxeBaseDamage` | 25 | урон за удар (запрос; сервер клампит 1..60, вид умножает на `AxeDamageScale` = 1.0) |
| `AxeSwingDuration` | 0.52 с | длительность анимации свинга |
| `AxeHitTime` | 0.24 с | момент запроса удара (свежая трассировка) |
| `AxeCooldownSeconds` | 0.12 с | пауза после свинга; эффективный интервал удара 0.64 с |

Seed удара: `((LocalSeed * 31 + HitCounter * 17) & 0xFF) | 1` — передаётся в `RequestAxeHit` и далее в
`AuthoritativeAxeHit` (косметика: щепки/звук). RPC-валидация (`Server_RequestAxeHit_Validate`):
`TargetId != 0`, `TargetKind <= Shrub`, `Damage` конечен и в [1, 100], векторы без NaN и конечны,
`|HitDirection|^2 >= 0.25`.

### Модель топора в руках

* Путь: `/Game/Meshes/Vegetation/SM_Axe.SM_Axe` (`GAxeMeshPath`), загружается один раз в `BeginPlay`
  (`LoadObject<UStaticMesh>`, `LOAD_NoWarn | LOAD_Quiet`); при отсутствии ассета остаётся цилиндр Stage 1.
  В AXE режиме `ToolMesh->SetStaticMesh(AxeToolMesh)` + `EmptyOverrideMaterials()` (слоты `Handle → MI_CutWood`,
  `AxeHead → MI_iron` из ассета), масштаб `GAxeMeshScale = (1, 1, 1)`; в MINER режиме возвращаются исходный
  цилиндр, его масштаб `(0.022, 0.022, 0.21)` и `ToolMaterial`.
* Фактические габариты `SM_Axe` (из `SourceArt/Vegetation/import_report.json`): длина 77.7 см, origin в
  середине рукояти, рукоять вдоль локального `+Z` (торец −37.5 см, голова +40.2 см), голова в `+Z`,
  режущая кромка направлена в локальный `+Y` (габариты `Y −5.3..+16.2`, толщина `X ±2.7`).
* Поза покоя (относительно камеры): `GAxeRestLocation = (40, 21, −24)`, `GAxeRestRotation = (Pitch 19°, Yaw 168°, Roll 7°)`.
  `Yaw ≈ 168°` разворачивает кромку (`+Y`) влево-вперёд, к перекрестию; `Pitch +19°` наклоняет рукоять вверх-вперёд.
  Аддитивная анимация свинга (`Pitch += s·58°`, `Yaw += −s·13°`, `Roll += −s·30°`, смещение `X += (s·11 − 2) см`,
  `Y += s·5 см`, `Z += −s·9 см` + шаговый bob; `s ∈ [−1..1]`: замах `s = −1`, удар `s = +1`) в этой ориентации
  читается как замах «голова назад-вверх» → рубящий удар вперёд-вниз. Константы подобраны расчётом по
  габаритам меша (в `-nullrhi` визуально не проверялись); при смене ассета/ориентации правятся в
  `ExoPlayerCharacter.cpp` (`GAxeRestLocation`, `GAxeRestRotation`, `GAxeMeshScale`).

## 3. Урон, здоровье, число ударов

* `FExoSpeciesDef::BaseHealth` (деревья): Spruce 110, Fir 100, Pine 125, Birch 75, Oak 165, Beech 135.
* Генератор задаёт `Spawn.MaxHealth = BaseHealth * (0.8 + 0.4 * Size01)` → диапазон ±20 %.
* Кусты: Low 28, Thicket 36, Tall 45, Broad 40 (тоже ×0.8..1.2).
* `AxeDamageScale = 1.0` у всех видов → `EffectiveDamage = 25`.
* `Health' = max(0, Health - 25)`; при `Health' > 0` дерево остаётся стоять, при `0` — валится (`Fell`, `Cause=Chopped`).

Число ударов до падения (25 урона, `ceil(MaxHealth / 25)`, с учётом разброса размера):

| Вид | BaseHealth | MaxHealth (×0.8..1.2) | Ударов |
|---|---|---|---|
| Birch | 75 | 60..90 | 3..4 |
| Fir | 100 | 80..120 | 4..5 |
| Spruce | 110 | 88..132 | 4..6 |
| Pine | 125 | 100..150 | 4..6 |
| Beech | 135 | 108..162 | 5..7 |
| Oak | 165 | 132..198 | 6..8 |
| Shrubs | 28..45 | 22..54 | 1..3 |

`DamageStage` вычисляет субсистема: `clamp(ceil((1 - Health'/MaxHealth) * 4), 1, 4)` для выжившего дерева;
при падении — `4`. В `AExoTreeActor` стадия (0..4) задаёт «рост» выемки: `Growth = clamp(Stage / 4, 0.12, 1)`.

Позиция удара (субсистема): `HitHeightCm = clamp(HitPoint.Z - Base.Z, 20, Height-100)` (деревья),
`HitYawDegrees = YawFromVectorXY(HitPoint - Base)` — **мировой yaw из центра ствола в сторону точки удара**
(сторона, с которой рубит игрок). `AExoTreeActor` трактует `HitYawDegrees` так же.

## 4. Визуализация выемки (Stage 2.5: читаемый «укус» топора на стволе)

* `AExoTreeActor` — корень `USceneComponent` в основании дерева (pivot = base, yaw = yaw дерева), к нему прикреплены:
  * `TreeMesh` (`UStaticMeshComponent`, `NoCollision`, `Movable`): меш из
    `FExoVegetationRenderLibrary::GetMeshEntry(Species, Variant, false)` через `LoadMesh`. Масштаб компонента =
    `InScale`, относительный Z = `GroundOffsetCm` (как в HISM `AddInstanceInternal`, без умножения на масштаб).
    Если меша нет — заглушка: `/Engine/BasicShapes/Cylinder` с размерами `2R × 2R × H` и тёмно-коричневым MID
    (`BasicShapeMaterial`); тогда радиус выемки = `TrunkRadiusCm`. Материалы манифест-меша не переопределяются
    (`EmptyOverrideMaterials`).
  * `NotchMesh[0..5]` — `UProceduralMeshComponent` (создаются лениво, `NewObject` + `AddInstanceComponent` +
    `RegisterComponent`, без коллизии, с тенями), до 6 различных мест удара. Последний (новый) удар растёт
    со стадией; предыдущие «замораживаются» на достигнутом размере. При седьмом новом месте самая старая запись
    вытесняется. Повторный удар в пределах 28° и 45 см от нового места углубляет ту же выемку.
  * `ButtCapMesh` — weathered-спил комля радиусом `0.84 × базовое кольцо ствола` (`z = 0.5 см`, нормаль `−Z`):
    3 секции PMC (палитра 5/6/7: сердцевина `(0.42,0.34,0.24)`, средние кольца `(0.30,0.24,0.17)`, тёмный обод
    `(0.14,0.10,0.07)`), 6 концентрических колец с сильным AO-градиентом (0.96 → 0.24), 6 тёмных радиальных
    трещин (сужающиеся полосы чуть впереди торца) и короткая тёмная внутренняя «втулка» (`z 0.5→12 см`,
    радиус `1.0→1.20·Rcap`), закрывающая кольцевой зазор до стенки коры. Закрывает открытое дно трубки ствола;
    в стоячем дереве под землёй, у поваленного — тёмный спил, заведомо темнее древесины зарубки.
    Перестраивается в `ApplyTreeMeshVisual`.
  * `TrunkCollision` (`UCapsuleComponent`) — см. раздел 6.
  * `Effects` (`UExoVegetationEffectsComponent`) — щепки/звук, см. раздел 5.
* **Радиус видимого ствола** (`ComputeNotchVisualRadiusCm`, `ExoTreeActor.cpp`): выемка строится не от игрового
  `TrunkRadiusCm` напрямую, а от видимого радиуса ствола:
  * Лиственные (oak/beech/birch, процедурные меши): `R(z) = (Top + (R0 − Top)·(1 − z/(H_mesh·100·Scale·LeaderT))^TaperExp) · flare(z) · Bias`.
    Таблица `GetTrunkVisualProfile` повторяет `BROADLEAF` из `Scripts/vegetation/gen_vegetation_meshes.py`
    (Birch: H 12.2 м, r0 0.165, taper 1.05, leader 0.93, flare 0.22, bias 1.03; Oak 14.6/0.48/1.05/0.72/0.30/1.02;
    Beech 16.4/0.38/1.05/0.88/0.24/1.04). `Bias` компенсирует разброс вариантов и нормализацию высоты; результат
    клампится в `[0.5·TrunkRadiusCm, 1.35·TrunkRadiusCm]`. Для бирки 969 см / scale ≈ 0.85 на 105 см `visualR ≈ 13–14 см`
    (игровой радиус 17 см), т.е. ~0.74–0.78 базового.
  * Хвойные (spruce/fir/pine) используют меши Frostscape `SM_Hemlock_A..F` (масштаб `Scale × Entry.Scale`,
    радиус ствола на высоте груди 120–160 см ≈ 0.75–0.85 базового): та же формула профиля вида берётся как
    форма сужения, но нормируется на `0.80 · TrunkRadiusCm` на высоте 140 см: `R(z) = 0.80·Rg·Shape(z)/Shape(140)`
    (кламп `[0.22·Rg, 1.15·Rg]`; у земли с flare выходит ~1.0·Rg). Срез комля (`ButtCapMesh`) для хвойных = `1.02·Rg`.
  * `ApplyTreeMeshVisual` учитывает `FMeshEntry::Scale` (как HISM): `TreeMesh` scale = `clamp(Scale · Entry.Scale, 0.05, 8.0)`;
    ground offset по-прежнему в world-Z (см); для fallback-цилиндра радиус выемки = `TrunkRadiusCm`.
  * Лог `TreeActor ... standing` пишет `visualR`.
* **Геометрия выемки** (локальное пространство корня; `CenterZ = clamp(HitHeightCm, 35, Height−100)`,
  `LocalOutYaw = normalize(HitYaw − TreeYaw)`, `U` — наружу к рубящему, `Tang = Z × U`, `Up = Z`):
  * **Проход 2 (flush-разрез):** «линза» на цилиндре радиуса `R`: угол `φ ∈ [−A, +A]`, `A = lerp(34°, 50°, G)`
    (раскрыв 68°…100°), полувысота `h(a) = Hm·(1 − a²)^0.58`, `a = φ/A`, `Hm = min(R·lerp(0.30, 0.46, G), 0.30R + 9)` см
    (стадия 1 — узкий неглубокий разрез, стадия 4 — глубокий валёжный; ствол виден с обеих сторон даже на 4/4).
  * 14 колонок по углу × 10 полос по высоте (11 рядов: b = +1 верхняя кромка → −1 нижняя кромка).
    Радиус поверхности реза: `R + BackGap + LipExtra·|b|^1.6`, `BackGap = clamp(0.012R+0.24, 0.30, 0.66)`,
    `LipExtra = clamp(0.008R+0.14, 0.18, 0.30)` — вся выемка лежит не более чем на ~1 см впереди коры (flush,
    без «чаши» и без приподнятого воротника). Тёмное кольцо коры (секция 3): тонкая полоса от `0.965R` (у самой
    коры) до кромки реза, по углу ×1.07, по высоте `+clamp(0.045R+0.55, 0.8, 2.2)` см.
  * Иллюзия полости — цветом и нормалями: свежая светлая древесина только в верхних ~32 % (b ≥ 0.36) — освещённая
    верхняя грань запила; ниже — тёмная полость (`|b| ≤ 0.54`: deep + почти чёрная полоса апекса `|b| ≤ 0.10`),
    замкнутая тёмно-коричневым нижним ободом (нижние ~23 %). Палитра MIDs от `MI_CutWood` (`BaseColorTint`):
    0 — свежее дерево `(1.00,0.86,0.64)`; 1 — тёмно-коричневый `(0.19,0.13,0.08)`; 2 — глубокая тень
    `(0.06,0.038,0.022)`; 3 — кора-обод `(0.10,0.07,0.045)`; 4 — апекс `(0.02,0.013,0.008)`; 5/6/7 — торец
    `(0.42,0.34,0.24)/(0.30,0.24,0.17)/(0.14,0.10,0.07)`. Для 2/4 дополнительно `RoughnessBias=0.18`,
    `Desaturation=0.55`, `AOStrength=1`; для 1/3/7 — `RoughnessBias=0.10`, `Desaturation=0.35` (если параметры
    есть у родителя). Fallback без `MI_CutWood` — MIDs от `BasicShapeMaterial` с той же палитрой.
    Vertex color: `R=G=0`, `B` — AO (верх 1.0 при b=1 → 0.78 при b=0.36; полость 0.28…0.78; низ 0.50…0.28).
  * Нормали — гладкие по сетке (центральные разности `NotchGridNormal`), смешанные 55/45 с радиально-осевой
    «shade»-нормалью `normalize(Radial + Up·tilt)` (tilt вверх до 0.55·b на светлой верхней грани, вниз в
    полости), так что разрез следует изгибу ствола и не засвечивается как плоская пластина. Ориентация каждой
    грани проверяется по правилу UE (`front normal = cross(C − A, B − A)`) (материал односторонний).
  * Бюджет: 10 полос × 14 × 2 + 2 полосы обода × 14 × 2 = 336 треугольников на выемку (6 ≈ 2k), 5 секций PMC;
    тени включены. UV = см/18.
* **Прогрессия**: `Growth = {1: 0.30, 2: 0.56, 3: 0.80, 4: 1.0}` (стадия из субсистемы). Повторный удар в то же
  место (≤ 28°, ≤ 45 см от новой выемки) поднимает `Growth` до `max` — выемка углубляется и расширяется; удар в
  другое место добавляет новую выемку (до 6).
* **Восстановление и падение**: `InitStanding` пересобирает выемки из (`Stage`, `LastHitHeight`, `LastHitYaw`), но
  **только если `LastHitHeightCm > 0`** (дерево, упавшее от потери опоры без рубки, фиктивной зарубки не получает).
  `BeginFalling` повторно применяет `LastHitHeight/Yaw` со стадией 4 (`DamageStage = 4`): фатальный удар идёт в
  `StartFellingServer → SyncTreeActor → BeginFalling` без `ApplyDamageVisual`, и дерево, стоявшее на стадии 2–3,
  иначе упало бы с недорубленной выемкой. Выемки — дочерние компоненты `Root`, поэтому вращаются вместе со
  стволом; после падения глубокий клин виден у комля (рот обращён вверх, к игроку).
* Ограничение: выемка — накладная рельефная геометрия поверх непрозрачного ствола (булева вырезания нет):
  «глубина» — это тёмный шов + вогнутый профиль реза и приподнятая губа. Точность зависит от таблицы профиля
  ствола: при смене параметров стволов в генераторе (Agent I) `GetTrunkVisualProfile` нужно перекалибровать,
  иначе выемка может слегка «парить» (ствол тоньше профиля) или подтапливаться (толще). Наклон ствола в меше
  (≤ 5 см на высоте удара) не учитывается — перекрывается шириной рта и губой.

## 5. Щепки, листва и звук

`UExoVegetationEffectsComponent` (на каждом `AExoTreeActor` и на `AExoPlayerCharacter` для кустов):

* Пул: до 64 активных щепок на компонент; `UInstancedStaticMeshComponent` на стиль (`Wood`, `Foliage`), создаётся
  лениво при первом использовании: `/Engine/BasicShapes/Cube`, 64 инстанса с нулевым масштабом, `NoCollision`,
  без теней, без decals, `AbsoluteLocation/Rotation/Scale` (пул живёт в мировых координатах и не вращается
  вместе с падающим деревом). Материал: `MI_CutWood` для дерева (fallback MID `(0.55,0.38,0.2)`), для листвы —
  MID `(0.16,0.27,0.10)`.
* Симуляция в `TickComponent` (компонент тикает только пока есть живые щепки): гравитация 1080 см/с², лёгкое
  сопротивление, кувыркание (кватернион вокруг случайной оси), размер 2.2–6.5 см (сплюснутые «щепки»
  1 : 0.62 : 0.38), жизнь 0.55–1.15 с, за последние 0.18 с сжимаются в ноль; исчезают при `Z < FloorZ` или
  по возрасту. Баллистика кинематическая — Chaos-актёров/тел на щепку нет. `MarkRenderStateDirty` — один раз
  на пул за тик (после `UpdateBounds`).
* События:
  * удар по дереву (`ApplyDamageVisual(..., bPlayEffects=true)`): 8–14 древесных щепок из точки удара наружу
    (в сторону рубящего) + звук `S_Chop_Wood_1..3`; при `Stage >= 4` или `Health <= 0` дополнительно `S_Chop_Break_1..2`.
  * старт падения: `S_TreeCreak_1..2`; при `u > 0.5` — `S_TreeFall_1..2`; удар о землю (`FinishFall`, если
    `bPlayEffects`) — `S_TreeImpact_1..2` + `SpawnFallImpactBurst`: 26 щепок (половина листва/хвоя, половина
    кора/дерево) вдоль упавшего ствола, сильнее у основания.
  * куст (локально у атакующего, `AExoPlayerCharacter::PerformAxeHit`): 8–12 листовых щепок + тихий
    `S_ShrubBreak` (0.55 громкость) на несмертельном ударе; на добивающем — громкий `S_ShrubBreak` + 12
    древесных щепок. Кусты не имеют актора, поэтому это чисто локальная косметика (другие клиенты видят
    только исчезновение HISM по событию `ShrubRemoved`).
* Звук (`ExoVegAudio`): имена `/Game/Audio/Vegetation/S_Chop_Wood_1..3`, `S_Chop_Break_1..2`, `S_TreeCreak_1..2`,
  `S_TreeFall_1..2`, `S_TreeImpact_1..2`, `S_ShrubBreak_1..2`. `LoadVegSound` кэширует найденные
  `TStrongObjectPtr<USoundBase>` и отсутствующие имена (один Verbose-лог на отсутствующий ассет); нет ассета —
  тишина, без краша. `PlayRandomVegSound` выбирает вариант `FMath::RandRange` и добавляет pitch-jitter ±6 %.
  Воспроизведение: `UGameplayStatics::PlaySoundAtLocation(..., Attenuation)` с транзиентным
  `USoundAttenuation` (Sphere, inner 6 м, falloff 65 м, NaturalSound, −60 дБ), поэтому ассетам SoundWave не
  нужны собственные attenuation-настройки. Если у SoundWave/аудио-устройства нет рендера (dedicated server,
  `-nullrhi`) вызовы безопасны.
* Бюджет: максимум ~64 живых щепок на дерево (2 ISM-компонента) и 64 на персонажа; при переполнении
  переиспользуется слот/запись с наименьшим остатком жизни. Никаких `USoundWave`-потоков и частиц Niagara.

## 6. Падение: кривая, rest-resolver, коллизия

Состояния: `Standing → Falling → Felled` (плюс `SnapFelled` может сразу перевести в `Felled`).

### `BeginFalling(Id, Species, Variant, BaseLocationCm, YawDegrees, Scale, HeightCm, TrunkRadiusCm, FallYawDegrees, Cause, bPlayEffects)`

* **Поза покоя вычисляется один раз в `BeginFalling`** (`ResolveFallRest` → `UVegetationSubsystem::ComputeFelledRestTransform`,
  иначе `ComputeFallbackRest`) и кэшируется: `FallRestLocationCm`, `FallRestRotation`, `FallRestQuat`, `bFallRestResolved`.
* База: `Q0 = FRotator(0, YawDegrees, 0)`, `Axis = normalize(Z × FallDir)`, `FallDir = (cos(FallYaw), sin(FallYaw), 0)`.
* Длительность: `T = clamp(sqrt(2·H / g_eff), 1.6, 4.2) с`, `g_eff = 450 см/с²` → 12 м ≈ 2.31 с, 18 м ≈ 2.83 с,
  22 м ≈ 3.13 с. `u = t / T`, вес наклона `w(u) = u^2.15` (монотонный, `w(0)=0`, `w(1)=1`) — медленный наклон,
  затем быстрый «шлепок»; высокочастотного покачивания/рыскания у обычного падения нет.
* Каждый тик `ApplyFallPose(u)` строит позу как чистую функцию `u`:
  * Вращение: `Q(u) = Slerp(Q0, QRest, w(u))` — дуга большого круга в плоскости падения; наклон крена/тангажа
    рельефа уже внутри `QRest`, так что ось шарнира всегда горизонтальна. `Slerp(Q0, QRest, 1) = QRest`.
  * Позиция корня: `P(u) = lerp(BaseLocationCm, FallRestLocationCm, w(u)) − Up · DigIn · sin²(πu)`,
    `DigIn = clamp(0.42·TrunkRadiusCm, 2.5, 22) см` — комель/корни «вгрызаются» на несколько см в грунт в
    середине падения (для бирки 969 см / R 17: до −5.6 см на `u≈0.45`) и плавно поднимаются к утопленной
    позе покоя; `sin²(πu)` равно нулю на `u=0` и `u=1`.
  * `Cause = SupportLost`: дополнительный плавный «бугор» преднаклона `+0.075·sin(πu)^0.85` рад и затухающее
    покачивание `+0.022·sin(9t)·sin(πu)^1.5·(1−u)` рад — обе добавки ровно 0 при `u=0` и `u=1` (старт без
    рывка, посадка без рывка). У падения от рубки (`Chopped`) добавок нет.
* `TrunkCollision` выключен; каждый тик `SetActorLocationAndRotation(P(u), Q(u), TeleportPhysics)`.
* Анимация детерминирована только от полей события (`BaseLocation`, `Yaw`, `HeightCm`, `FallYaw`, `Cause`),
  параметров вида/масштаба и функции resolver'а (чистое SDF-сэмплирование); одинакова на сервере и клиентах
  (с точностью до момента старта и шага кадров).

### Rest-resolver (`ComputeFelledRestTransform`, Stage 2.5)

Чистое SDF-сэмплирование (`TopGroundZAt`, 12 станций вдоль `D·Length`, `Length = clamp(0.86·H, 320, 2600)`):

1. Двухпроходная проверка высот: грубый уклон у основания (станции 0 и 0.45) задаёт опорную высоту для дальних
   станций, чтобы крутой склон оставался в окне `TopGroundZAt` (`RefZ +1200…−900`).
2. Желаемая высота оси ствола на станции: `E(s) = Ground(s) + BedFrac·R(s)`, где `BedFrac = 0.45`,
   `R(s) = TrunkRadiusCm·(1 − 0.45·clamp(s/(0.55H)))` — ось комля на `0.45·R` выше грунта (нижняя половина
   комля/корней утоплена), к кроне просвет убывает до `0.45·0.55·R`.
3. `RootZ / Slope` — взвешенная МНК-прямая через `E(s)` с весом `1/(1 + s/350 см)` (акцент на нижней части
   ствола), `Slope` клампится в `[−0.34, +0.36]` (ограничение «носом в склон»).
4. Комель ставится точно на `E(0)`; затем (а) подъём всей прямой до `MaxButtLift = 0.55·R` (не даём корню
   висеть в воздухе), (б) доворот вверх `Slope = max(Slope, max_i (E_i − RootZ)/s_i)` — чтобы жёсткий ствол
   не входил в бугры/склон, (в) финальный подъём (с тем же потолком), если кламп уклона оставил бугор.
   Провалы (ямы) ствол просто перекрывает.
5. Поворот `Q = Quat(normalize(Z × D3), acos(Z·D3))`, `D3 = normalize(D.X, D.Y, Slope)`; `OutLocation = (Base.X,
   Base.Y, RootZ)` — комель остаётся на старом месте, локальный `+Z` смотрит вдоль ствола. `SnapFelled`,
   baseline и `BeginFalling` используют ровно эту позу.

### Завершение (`FinishFall`, при `u >= 1`)

1. Берётся **кэш из `BeginFalling`** (`FallRestLocationCm/Rotation`, resolver `terrain` либо `fallback`).
   Предел `ApplyFallPose(u→1)` равен этой позе точно (`w(1)=1`, `sin²(π)=0`, `Slerp(...,1)=QRest`), поэтому
   скачка/подскока в момент посадки нет.
2. Fallback (если субсистема недоступна/не инициализирована при старте падения): `OutLoc = BaseLocationCm`,
   `OutRot = (Quat(Axis, π/2) · BaseRotQuat).Rotator()` — тот же предел при `u→1`.
3. Состояние `Felled`, тик актора выключается, актор ставится в `RestLoc/RestRot` (`TeleportPhysics`),
   настраивается коллизия, проигрываются impact-эффекты (если `bPlayEffects`) в позе покоя, пишется Log
   `Tree <id> (<species>) felled: rest=... resolver=terrain|fallback ...`; в `BeginFalling` лог
   `falling: ... rest=(...) rot=(...) resolver=terrain|fallback` печатает уже разрешённую цель.
4. `OnSettledCallback(this, TreeId, RestLoc, RestRot)` вызывается **ровно один раз** (флаг `bSettledNotified`),
   после чего функция сразу возвращает управление — колбэк субсистемы (`HandleFallSettled`) может уничтожить
   или переместить актор. На сервере это приводит к событию `Settled`.

### `SnapFelled(Id, Species, Variant, FinalLocationCm, FinalRotation, Scale, bPlayImpact)`

Мгновенная установка в авторитетную финальную трансформацию: состояние `Felled`, тик выкл., коллизия вкл.,
колбэк **не** вызывается (`bSettledNotified = true`). Если актор до этого падал (`Falling`) — падение
прерывается, `bPlayImpact` проигрывает impact-эффекты; если актор уже стоял в `Felled` (клиент завершил
падение сам, а затем пришёл `Settled`) — только уточняется трансформация, без повторного звука.
Если в акторе ещё не было `HeightCm/TrunkRadiusCm` (прямой `SnapFelled` без `InitStanding`), размеры берутся
как середина диапазона вида × `Scale`.

### Коллизия (`TrunkCollision`, `UCapsuleComponent`, потомок корня)

* Профиль `BlockAll`, object type `WorldStatic`, все каналы `Block` (включая `Visibility`), overlaps выключены,
  скрыта (`SetHiddenInGame`). `QueryAndPhysics`.
* **Стоящее повреждённое дерево**: `radius = 0.85·R`, `halfHeight = max(0.45·H, radius+2)`, относительная
  позиция `(0, 0, halfHeight)` — нижние 90 % ствола блокируют персонажа/камеру. Включается в `InitStanding`
  и остаётся при `ApplyDamageVisual`.
* **Падение**: коллизия выключается в `BeginFalling`.
* **Поваленное**: `radius = 0.9·R`, длина `L = clamp(min(0.70·H, 900), 140, 900)`, `halfHeight = max(L/2, radius+2)`,
  позиция `(0, 0, halfHeight)` — капсула идёт от основания вдоль локального `+Z`, который после rest-поворота
  лежит вдоль упавшего ствола. Включается в `FinishFall` и `SnapFelled`, остаётся навсегда (до выгрузки чанка).
* `TreeMesh` и выемки — `NoCollision`. Трассировка топора (`TraceAxeTarget`) — это запрос к реестру растений
  субсистемы, а не физический line trace, поэтому капсула ей не мешает. Горный line trace Stage 1
  (`ComputeMiningTarget`) использует `ECC_WorldStatic` и проверяет `Cast<AExoChunkActor>` — капсула дерева
  может перекрыть луч (в режиме кирки по стволу будет «no chunk in range»), это ожидаемо.
* Время жизни: актор не самоуничтожается (`SetLifeSpan(0)`), его удаляет/уничтожает субсистема при выгрузке
  чанка/смене мира (`RemoveTreeActor`/`ShutdownWorld`).

## 7. События и разделение клиент/сервер

Используются контракты `Networking/ExoVegEvents.h`: `Damage` (Health, Stage, HitHeightCm, HitYawDegrees),
`Fell` (FallYawDegrees, Cause), `Settled` (FinalLocation + FinalYaw/Pitch/Roll), `ShrubRemoved`, `Unstable`.
`AExoTreeActor` сам событий не создаёт и не отправляет: он лишь визуализирует состояние, а `HandleFallSettled`
субсистемы формирует `Settled`.

* **Authority (host/standalone)**: `Manager->AuthoritativeAxeHit` → `Veg->AuthoritativeAxeHit` → локальный
  `SyncTreeActor(play=true)` (выемка/щепки/звук сразу) + `SubmitVegetationEvents`.
* **Remote client**: `Server_RequestAxeHit` (надёжный, с валидацией) → сервер применяет и рассылает батчи
  `Client_ReceiveVegEventBatch`. Клиент фильтрует `Event.Sequence > LastReceivedVegSequence` (несеквенсированные
  `Sequence == 0` пропускаются всегда), обновляет `LastReceivedVegSequence`, `LatestVegSequence`,
  `VegEventsReceived`, `VegBatchesReceived`, вызывает `Manager->ApplyClientVegBatch(Filtered)`.
* **Veg-sync**: после завершения терраин-синка (`IsSyncComplete()`) и при готовности мира/растительности
  клиент один раз шлёт `Server_RequestVegSync(LastReceivedVegSequence)` → `Manager->HandleVegSyncRequest`.
  `Client_ReceiveVegSyncInfo` задаёт `LatestVegSequence`, `bVegSyncInfoReceived`, `bVegSyncComplete`;
  живые события, пришедшие позже, двигают фронтир и сохраняют `SYNCED`. При застревании (> 3 с без прогресса)
  запрос повторяется не чаще раза в 1.25 с. Состояние сбрасывается при смене seed (`ResetSyncState` →
  `ResetVegSyncState`), `ExoSeed`/`ExoResetWorld` работают как раньше (реинициализацию растительности делает
  Manager/субсистема).
* **Live vs. replay**: `Fell` в живом батче запускает анимацию (`BeginFalling`, `play=true`); `Settled`
  обычно приходит, когда клиентский актор ещё падает (снап + impact) или уже упал (тихое уточнение).
  Baseline-события (загрузка сейва, позднее подключение) применяются субсистемой с `bPlayEffects=false`:
  падение проигрывается без звука/щепок и завершается тем же resolver'ом; `Settled`-снапшот ставит
  трансформацию мгновенно.
* Сетевой контракт RPC (точные сигнатуры в `Character/ExoPlayerController.h`):
  `Server_RequestAxeHit(uint64, EVegTargetKind, FVector_NetQuantize, FVector_NetQuantizeNormal, float, uint8)`,
  `Server_RequestVegSync(uint32)`, `Client_ReceiveVegEventBatch(const FExoVegEventBatch&)`,
  `Client_ReceiveVegSyncInfo(const FExoVegSyncInfo&)`; вход: `RequestAxeHit(uint64, EVegTargetKind, const FVector&, const FVector&, float, uint8)`.
  Геттеры для HUD: `GetLastReceivedVegSequence()`, `IsVegSyncComplete()`, `GetVegEventsReceived()`,
  `GetLatestVegSequence()`, `GetVegBatchesReceived()`.

## 8. HUD

* Прицел: в AXE режиме — золотой при наличии цели (краснеет при HP ≤ ~25 %), белый без цели; под прицелом
  имя вида, `HP текущее / максимальное`, HP-бар с рисками 25/50/75 %, строка `TREE/SHRUB | дистанция | hold LMB…`.
  В MINER режиме — прежний прицел и полоса заряда.
* Панель информации: `Mode: AXE|MINER`, цель топора (`Aim <Name> (tree) | hp x/y | dist | cut N/4`) или прежний
  горный `Aim`/`Tool`, строка `Axe | reach | dmg | swinging/cooldown/ready | lamp`, ветер
  (`Wind <deg> | strength (eff) | m/s | gust [override]`), статистика растительности (2 строки), для клиентов
  `VegNet SYNCED/SYNC | veg seq x / y | batches | rx events`, затем прежние строки сети/FPS/вида отладки.
* Нижняя подсказка и меню (Esc): добавлены `LMB chop / mine`, `R axe-mining mode`, `Q mining tool`,
  команды `ExoWind`, `ExoVegDensity`, `ExoFellNearest`, `ExoVegInfo`.
* Debug-оверлей `EExoDebugView::Vegetation` (8): `Veg->CollectDebugPlants(CamLoc, 3500 см, 80)`; для каждого
  растения (removed пропускаются, сортировка по близости):
  * линия ствола: стоящие — вверх на `HeightCm`, поваленные — вдоль `FallDirection` (до 14 м); кусты — короткая
    вертикальная линия;
  * крест центра масс (cyan) в `Base + Z·CenterOfMassHeightCm` (для поваленных — вдоль ствола);
  * круг опоры у основания (radius `1.25·R + 8`), цвет: зелёный / красный при `bUnstable`;
  * стрелка направления падения для `Felled`/`Falling`/`Unstable`;
  * подпись (до 26 ближайших): `<speciesKey> #<6 hex> <state> hp x/y s<stage>[ !]`;
  * цвета: зелёный — Standing, жёлтый — Unstable/`bUnstable`, оранжевый — Damaged, красный — Falling,
    серо-синий — Felled, пурпурный — Shrub.
  * легенда: счётчики нарисованных/нестабильных/повреждённых/падающих/поваленных, расшифровка цветов и
    маркеров, `chunks | HISM comps | visual instances (grass) | tree actors (falling) | pending fell | modified`,
    `trees standing/damaged/felled | shrubs (removed) | density T/S/G | veg gen last/avg ms`.
  * `F4`/`ExoDebugView` теперь циклируют 0..8; прежние 7 видов не изменены.

## 9. Отладочные команды

| Команда | Действие |
|---|---|
| `ExoWind <dirDeg> <strength>` | `UExoWindSubsystem::SetWindOverride(normalize(dir), clamp(strength, 0, 1.5))`; `strength < 0` → `ClearWindOverride()`. Тост + лог. |
| `ExoVegDensity <tree> <shrub> <grass>` | `UVegetationSubsystem::SetDensityScales(clamp01, clamp01, clamp01)`. |
| `ExoFellNearest [fallYaw]` | только authority. Ищет ближайшее дерево в 40 м от вида игрока (`FindNearestTree`), вызывает `DebugFellTree(Id, yaw, Debug)`. Без аргумента (или `< -9000`) — падение от игрока (`viewYaw + 180°`). Тост + лог. |
| `ExoVegInfo` | Пишет в лог 4 строки `GetStats()` (seed, chunks, gen ms; trees/shrubs/grass; actors/modified/HISM/instances; density + wind) и показывает компактный тост. |
| `ExoAxeTest` | QA-хук (authority): находит ближайшее дерево в 150 м, телепортирует к нему локального pawn (≈ `R+170` см перед стволом), шлёт реальные `RequestAxeHit` каждые 0.7 с (урон 25, `EVegTargetKind::Tree`), ждёт `Felled && bFelledSettled`; пишет `ExoAxeTest: target ...`, `hit N -> ...`, `PASS ...` или `FAIL ...` (таймаут 30 с). Повторный вызов — отмена. Удобно для headless-прогона: `-ExecCmds="ExoAxeTest"`. |
| `ExoDebugView 8` / `F4` | оверлей растительности. |
| `ExoTool N` | выбор горного инструмента (переключает в MINER). |

Остальные команды Stage 1 (`ExoSeed`, `ExoResetWorld`, `ExoSave`, `ExoDig`, `ExoTeleport`, `ExoSetTime`,
`ExoHelp`) сохранены; `ExoDebugView` клампится до 8.

## 10. Задел на Stage 4 (ресурсы)

* В `EVegEventType` зарезервированы `LogCreated = 6` и `TreeDestroyed = 7` — в Stage 2 не эмитятся.
  `AExoTreeActor` их не генерирует; будущий распил поваленных стволов может переиспользовать:
  * `FExoPlantInfo::CurrentPositionCm` / rest-трансформу (`SnapFelled`) как позу бревна,
  * капсулу `TrunkCollision` как область взаимодействия/секции распила,
  * `GetTrunkRadiusCm()`, `GetHeightCm()`, `GetSpecies()` для выхода брёвен/досок,
  * `AExoVegetationEffects::SpawnChips(..., Wood)` для щепок распила.
* Логичное расширение: событие `TreeDestroyed` (пень/исчезновение актора) + `LogCreated` (спавн предметов);
  `AExoTreeActor` уже отделяет `State` от `Mods` субсистемы, поэтому «поваленное → распиленное → пень»
  добавляется без изменения кривой падения.
* Ослабление / повторное укрепление опоры (`Unstable`) уже приходит событиями и обрабатывается субсистемой;
  `AExoTreeActor::InitStanding` при `bPlayEffects=false` показывает текущее состояние повреждений.

## 11. Ограничения и что не проверено

* **Не проверено вживую в оконном рендере**: визуальное качество выемок, поза и масштаб `SM_Axe`, читаемость
  щепок, звук и HUD-оверлей проверялись только сборкой, headless-самотестом (57/57) и headless-прогоном
  `ExoAxeTest` (см. ниже). Конвейер ассетов к этому моменту уже создал `SM_Axe`, `MI_CutWood`,
  `Audio/Vegetation/*` (включая все `S_Chop_*`, `S_Tree*`, `S_ShrubBreak_*`) и манифест, поэтому в последнем
  прогоне грузились настоящие ассеты (под `-nullrhi` — без реального рендера/звука); при их отсутствии
  работают fallback-ветки (цилиндр, `BasicShapeMaterial`, тишина).
* **Поза `SM_Axe`**: `GAxeRestLocation(40,21,-24)`, `GAxeRestRotation(Pitch 19°, Yaw 168°, Roll 7°)`, масштаб 1.0 —
  рассчитаны по габаритам меша (рукоять `+Z`, кромка `+Y`, длина 77.7 см), но не отполированы на глаз в окне.
  При другом pivot/orientation меша или других вкусовых предпочтениях правятся три константы в
  `ExoPlayerCharacter.cpp`. Без ассета используется прежний цилиндр с прежней анимацией (чуть меньший размах).
* **Клиенты**: сетевая синхронизация рубки/падения проверена только на уровне контрактов и сборки; живой
  тест «dedicated/listen server + 2 клиента, позднее подключение» — за интегратором/QA.
* **Падение — кинематическое** (Stage 2.5): ствол не сталкивается с рельефом/другими деревьями во время
  падения и не наносит урон/не толкает персонажей; поза покоя кэшируется в `BeginFalling`, и предел анимации
  при `u→1` точно совпадает с ней — скачка при `FinishFall` нет. Resolver гарантирует непроникновение ствола
  в бугры/склон только в позе покоя (во время падения ствол всегда выше неё, кроме намеренного «вгрызания»
  комля на `DigIn`). На очень крутом подъёме (> `MaxSlope = 0.36`) или при нехватке `MaxButtLift` крона/конец
  ствола могут слегка входить в склон. «Утопление» комля оценивается по игровому `TrunkRadiusCm`; визуальный
  радиус комля из профиля меша может отличаться на ±20 %.
* **Коллизия поваленного дерева** — одна капсула вдоль нижних `min(0.70·H, 900)` см ствола, без ветвей и
  кроны; перепрыгивается персонажем (высота капсулы ≈ 2R).
* **Щепки** не сталкируются с землёй (исчезают по высоте/времени), максимум 64 на компонент; это сознательный
  компромисс без Chaos/Niagara.
* **Кусты**: щепки/звук только у локального атакующего (нет актора куста), у остальных клиентов — только
  исчезновение HISM.
* **Veg-sync** использует простой упорядоченный фронтир (`Sequence > LastReceivedVegSequence`), без
  out-of-order окна `FExoVegSyncTracker`; расчёт на надёжные упорядоченные RPC одного канала. При потере
  пакетов/дырах восстановление идёт через повторный `Server_RequestVegSync(LastReceivedVegSequence)`.
* **Трассировка топора** идёт по детерминированному реестру субсистемы (цилиндры стволов), а не по мешам;
  выемки — накладная геометрия; реального разрушения меша ствола нет.

## 12. Как проверить (для интегратора / QA)

1. Сборка: `Scripts\build.ps1 -Target Editor` и `-Target Game` — обе проходят (Development, Win64).
2. Headless-самотест: `UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout`
   — 57 проверок, 0 ошибок (включая загрузку модуля с новыми классами).
3. Headless-прогон топора (standalone, без RHI):
   ```
   UnrealEditor.exe ExoWorld.uproject "/Game/Maps/ExoWorld?Seed=12346?SaveSlot=AxeSmoke?ResetSave=1" ^
     -game -nullrhi -nosplash -unattended -ExecCmds="ExoAxeTest"
   ```
   В логе ожидаются строки `ExoAxeTest: target ...`, `TreeActor ... standing: ...`, `Tree <id> falling: ...`,
   `Tree <id> felled: ... resolver=terrain`, `ExoAxeTest: PASS tree #... felled after N hit(s)`.
   (N = `ceil(MaxHealth / 25)`; для Birch 60..90 HP это 3..4 удара. Если цель не найдена за 30 с — `FAIL timeout`.)
   Фактический прогон (seed 12346, standalone, `-nullrhi`): `target birch #184646 hp 63/63 height 969 cm radius 17 cm`
   → `hit 1` (hp 63→38, `TreeActor ... standing: ... hp=38/63 stage=2`), `hit 2` (hp 38→13), `hit 3`
   (`hp 13→0`, `Tree ... falling: fallYaw=-72 treeYaw=-64 height=969 radius=17 gravity=450 duration=2.08s cause=0`),
   через 2.08 с `Tree ... felled: rest=(-38850, 13410, 1362) rot=(p-18 y15 r-81) resolver=terrain elapsed=2.08s`,
   `HandleFallSettled` → `Tree ... settled at (...)`, `ExoAxeTest: PASS tree #184646 (birch) felled after 3 hit(s) in 4.19 s`.
   Ошибок/ensure/крашей в логе нет; путь полностью проходит через `PC->RequestAxeHit → Manager->AuthoritativeAxeHit →
   UVegetationSubsystem::AuthoritativeAxeHit → AExoTreeActor`.
4. В игре: `R` — переключение AXE/MINER (тост, строка Mode в панели, смена модели инструмента), ЛКМ по дереву —
   выемка растёт, летят щепки, дерево валится по кривой, после падения — удар, капсула ствола блокирует
   персонажа; `F3` + `F4` до «Vegetation» — линии стволов, метки центра масс, круги опоры, стрелки падения.
   `ExoFellNearest`, `ExoWind 90 1.2`, `ExoVegDensity 0.5 0.5 0.5`, `ExoVegInfo` — через консоль `~`.
5. Сеть: хост + клиент, рубка клиентом (сервер применяет и рассылает события; у клиента — те же выемки/щепки);
   подключающийся позже клиент получает `Fell`/`Settled` через veg-sync и видит поваленное дерево с коллизией.
6. **Stage 2.5 (Agent J), фактические прогоны:**
   * `ExoAxeTest` в `ExoPlayerController` теперь бьёт по БЛИЖНЕЙ к игроку стороне ствола
     (`BasePos − ToTree·R`); до этого синтетический `HitPoint` был на дальней стороне, и `HitYaw` разворачивал
     выемку от камеры.
   * Windowed seed 12346 (проход 2, слот `AxeJ12`, beech `#51c3ba`, 6 ударов, T=2.80 с): flush-разрез виден на
     2/4 (`G=0.56`), 3/4 (`G=0.80`) и 4/4 (`G=1.0`), сохраняется на падающем и поваленном стволе; тёмный спил
     комля `0.84×` с трещинами; `falling: rest=(-38621.3, 20204.2, 2131.3) rot=(p-48.4 y-42.2 r81.3)` =
     `felled: rest=(-38621, 20204, 2131) rot=(p-48 y-42 r81)`; `PASS` (6 ударов, 7.06 с). Прогон `AxeJ11`
     (проход 2 до финальной палитры) — камера `ExoAxeTest` на первых ударах смотрела мимо ствола (см. ниже).
   * Известная особенность: `ExoAxeTest` телепортирует pawn и не управляет обзором мыши, поэтому на части
     прогонов камера на hit2/hit3 ещё смотрит в сторону/вверх (в `AxeJ9`/`AxeJ12` — смотрит на ствол).
   * Windowed seed 12350 (слот `AxeJ8`, pine `#e56b58` на меше Frostscape hemlock, 6 ударов, T=2.81 с): выемка
     (радиус по хвойной формуле 0.80·Rg) видна и на стоящем (во время ударов), и на поваленном стволе; `PASS`.
   * Windowed reload слота `AxeJ5` (seed 12346, без `ResetSave`): `1 vegetation delta file(s)`, `Restored
     vegetation event log from disk: 7 events`, поваленная beech восстановлена с выемкой и спилом комля.
   * Headless seed 12346 (слот `AxeJ10`, `-nullrhi`, без RHI): `PASS` за 6 ударов; после автосейва (интервал 20 с)
     перезапуск без `ResetSave` — `1 vegetation delta file(s)`, `Restored ... 7 events`, ExoAxeTest пропускает уже
     поваленную beech и валит следующее дерево (oak `#712c68`) — `PASS`.
   * Ограничение камеры: `ExoAxeTest` не управляет обзором мыши; на некоторых seed'ах (как 12350) камера смотрит
     мимо цели, поэтому визуальную проверку conifer'а делали после `PASS` поворотом мыши (`Scripts/game_input.py move`).

---

## Stage 4 addendum (Agent ALDER) - superseded by `STAGE_4_TREES.md`

The Stage 2 chop/fell logic (`UVegetationSubsystem::AuthoritativeAxeHit` + `Vegetation/ExoTreeActor.*`) is no
longer used for trees. Tree hits (`EVegTargetKind::Tree`) are routed by `AExoWorldManager::AuthoritativeAxeHit`
to `UExoTreeSubsystem::ApplyAxeHit` (`Source/ExoWorld/Trees/`): per-tree HP, procedural V-notch, shake, chips,
terrain-aware hinge fall, `wood_log` grant through the Stage 4 inventory, `trees.exot` persistence and
`FExoTreeNetEvent` replication. Shrub hits still go to the vegetation subsystem. See `STAGE_4_TREES.md` §3-§5.
