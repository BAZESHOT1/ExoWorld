# STAGE 5 — инженерия: строительство, крафт, энергосеть и производство (аудит)

Реализация Stage 5 по контракту `STAGE_5_ARCHITECTURE.md`: локальные сетки строительства (Big 1 м / Small 0.25 м),
блочная строительная система по стадиям (каркас → серая кладка → готовый блок), крафт и инструменты, энергосеть
(солнечные панели, аккумуляторы, потребители), производство (обогатитель, сборщик), порты/конвейерная сеть предметов,
универсальная панель управления, сохранение в `structures.exost`.

Аудит охватывает общую сборку/тесты и зону ответственности **Agent MP**: сетевые RPC строительства в
`AExoPlayerController`, персистентность `Construction/ExoConstructionPersistence.cpp`, helper'ы инвентаря и
закрепление блоков за хотбаром в `Stage4/ExoInventoryComponent`, QA-команды (`ExoConDemo`, `ExoConInfo`, `ExoConPanel`,
`ExoConBuild`) и блок Stage 5 в `Tests/ExoSelfTestCommandlet.cpp`.

## 1. Сборка и тесты

| Проверка | Результат |
|---|---|
| `Build.bat ExoWorldEditor Win64 Development` | **Succeeded** |
| `ExoSelfTest` (headless `UnrealEditor-Cmd -run=ExoSelfTest`) | **319 проверок, 0 ошибок**, exit 0 (`Saved/Logs/ExoSelfTest_Stage5_MP.log`) |
| Stage 5: blocks (`ExoBlocks::SelfTests`) | 9 passed, 0 failed |
| Stage 5: grid (`ExoGrid::SelfTests`) | 19 passed, 0 failed |
| Stage 5: power (`ExoPower::SelfTests`) | 60 passed, 0 failed |
| Stage 5: industry (`ExoIndustrySim::SelfTests`) | 47 passed, 0 failed |
| Stage 5: itemnet (`ExoItemNetwork::SelfTests`) | 30 passed, 0 failed |
| Stage 5: crafting (`ExoItems::Stage5SelfTests`) | 8 passed, 0 failed |
| Stage 5: Agent MP (persistence / inventory / hotbar) | 23 passed, 0 failed |
| Stage 1–4 (регрессия) | 117 passed, 0 failed |

Итого: 117 (Stage 1–4) + 202 (Stage 5: 173 строки наборов агентов + 6 контрольных проверок непустых наборов +
23 проверки Agent MP) = **319 проверок**.

Блок «Stage 5: engineering (Agent MP)» добавлен в конец `ExoSelfTestCommandlet.cpp`: каждая PASS-строка наборов
`ExoBlocks`, `ExoGrid`, `ExoPower`, `ExoIndustrySim`, `ExoItemNetwork`, `ExoItems::Stage5SelfTests` становится
`Check(true, line)`, каждая FAIL-строка — `Check(false, line)`; плюс проверки персистентности (JSON round-trip
синтетической структуры из 7 блоков, пропуск неизвестных def id, отклонение повреждённых данных, файловый API
`Save`/`ParseFile`/`Load`/`ExportJson`), helper'ов инвентаря и хотбара.

## 2. Что реализовано (Agent MP)

### 2.1 Сетевые RPC строительства — `Character/ExoPlayerController.h/.cpp`

| Метод | Направление | Поведение |
|---|---|---|
| `Server_ConRequest(const FExoConRequest&)` (`Server, Reliable, WithValidation`) | клиент → сервер | `_Validate`: `Type` в диапазоне 1..13, конечные `Loc`, `Rot`, `FloatA`. `_Implementation`: `UExoConstructionSubsystem::Get(this)->HandleRequestServer(this, Req)`. |
| `Server_ConSyncRequest()` (`Server, Reliable, WithValidation`) | клиент → сервер | Валидация всегда true. Сервер обходит `Sub->GetStructures()` и **только этому** PC отправляет `Client_ReceiveConEvent` c `Type = StructureSync`, `GridId = Id`, `Blob = ExoConPersist::ExportStructureJson(*S)`. |
| `Client_ReceiveConEvent(const FExoConEvent&)` (`Client, Reliable`) | сервер → клиент | `UExoConstructionSubsystem::Get(this)->HandleEvent(Event)`. |

`UExoConstructionSubsystem::SendRequest` (GRID) на authority применяет запрос локально, на клиенте вызывает
`PC->Server_ConRequest(Req)`; `EmitEvent` на authority рассылает `Client_ReceiveConEvent` удалённым PC. Контракт
имен совпадает с GRID/UI.

### 2.2 Персистентность — `Construction/ExoConstructionPersistence.cpp`

Реализованы `ExoConPersist::Save`, `Load`, `ParseFile`, `ExportJson`, `ExportStructureJson`, `ImportStructureJson`.
В `ExoConstructionPersistence.h` добавлен только `#include "Construction/ExoConstructionTypes.h"` (заголовок стал
самодостаточным), в `ExoConstructionSubsystem.h` — аддитивный inline-метод `InstallLoadedStructures(...)`
(используется `ExoConPersist::Load`; GRID в `LoadFromDisk()` вызывает `ParseFile` напрямую и сам устанавливает
структуры — оба пути совместимы).

### 2.3 Инвентарь — `Stage4/ExoInventoryComponent.h/.cpp` (аддитивно)

- `bool ServerTakeFromSlot(int32 Slot, int32 Count, FExoItemStack& OutTaken)` — атомарно снимает до `Count` предметов
  из одного слота; `OutTaken` всегда перезаписывается (при отказе очищается); при изменении `NotifyChanged()`.
- `int32 ServerPutToSlot(int32 Slot, const FExoItemStack& Stack)` — кладёт максимум в указанный слот (слияние с
  одинаковым предметом до `MaxStack` или заполнение пустого слота), возвращает остаток; новые слоты не создаёт.
- `int32 ServerPutToAnySlot(const FExoItemStack& Stack)` — доливает существующие стопки, затем первый пустой слот;
  возвращает остаток (0 = всё размещено).
- `void NotifyInventoryChanged()` — публичная обёртка `NotifyChanged()` (рассылка `OnInventoryChanged`/`OnHotbarChanged`
  + `bDirty`), безопасна на компоненте без мира/BeginPlay.

### 2.4 Хотбар: закрепление блоков и авто-правило

- `UPROPERTY(ReplicatedUsing = OnRep_Hotbar) TArray<FName> HotbarBlockIds` (8 ячеек, `NAME_None` = нет блока),
  репликация `COND_OwnerOnly`; `GetHotbarBlockId(int32)` (невалидный индекс → `NAME_None`). Ячейка хотбара — либо
  слот предмета (`Hotbar[cell] >= 0`), либо закреплённый блок (`HotbarBlockIds[cell] != None`, `Hotbar[cell] == INDEX_NONE`).
- `RequestAssignBlockHotbar(int32, FName)` → `Server_AssignBlockHotbar` (`Server, Reliable`) → `AssignBlockHotbar_Server`:
  проверка `ExoBlocks::Find(BlockId)`; закрепление блока в ячейке (снимает привязку предмета в этой ячейке, предмет
  остаётся в слоте); если этот же блок закреплён в другой ячейке — закрепление переносится (дубликатов нет).
- `RequestClearHotbar(int32)` → `Server_ClearHotbar` (`Server, Reliable`) → `ClearHotbar_Server`: очищает и привязку
  предмета, и закреплённый блок; предмет остаётся в слоте; пустая/невалидная ячейка — без изменений и без рассылки.
- `AssignHotbar_Server` (привязка предмета) снимает закреплённый блок в этой ячейке (включая `SlotIndex == INDEX_NONE`);
  при обмене ячеек закреплённый блок переезжает в обменянную ячейку. `SwapHotbar_Server` меняет местами и привязки
  предметов, и закреплённые блоки.
- **Авто-правило хотбара** (`AutoAssignHotbarForSlot(int32 SlotIndex)`, вызывается из `GrantItem`, `Craft_Server`,
  `GrantStartingKit` и после загрузки в `LoadFromDisk`): автоматически в хотбар попадают только инструменты
  (`Def.Category == Tool`) и еда (`ExoItems::IsEdible`), в первую свободную ячейку (`Hotbar == INDEX_NONE` и
  `HotbarBlockIds == None`); если ячейка уже привязана к слоту с тем же item id — ничего не делает. Ресурсы,
  компоненты, руды, слитки, каркасы, предметы-блоки не привязываются.
- `GrantStartingKit`: хотбар очищается (`Hotbar` и `HotbarBlockIds`), затем авто-правило даёт ячейки 0..4:
  `tool_axe`, `tool_pickaxe`, `tool_mallet`, `berries`, `mushroom`; `plank` больше не привязывается вручную.
- Персистентность инвентаря: `hotbarBlocks` (массив строк, `""` = нет блока) в `player_<n>.exop`; старые файлы без
  поля загружаются со всеми `None`; при импорте неизвестные id блоков, дубликаты и блоки в ячейках с привязкой
  предмета отбрасываются.

## 3. Формат сохранения (version 1)

Путь: `Saved/WorldSaves/<slot>/structures.exost` (UTF-8 без BOM, компактный JSON, атомарная запись
`structures.exost.tmp` + `Move`). Слот санитизируется (`[A-Za-z0-9_-]`, ≤64 символов).

```
{ "version": 1, "nextId": N,
  "structures": [ {
      "id": 1, "owner": 256, "access": 1,
      "origin": {"x":..,"y":..,"z":..}, "rotation": {"x":..,"y":..,"z":..,"w":..}, "gridKind": 0,
      "power": {"gen":..,"use":..,"charge":..,"discharge":..,"stored":..,"capacity":..,"balance":..},
      "version": 86,
      "blocks": [ {
          "index": 0, "def": "wood_wall", "cell": {"x":0,"y":0,"z":0}, "localRot": {"x":0,"y":0,"z":0,"w":1},
          "progress": 100, "enabled": true, "batteryMode": 0, "chargeWh": 0,
          "machineState": 0, "currentRecipe": "", "progressSeconds": 0, "progressTotal": 0,
          "requestedPowerW": 0, "requestPower": false, "powered": false, "outPowerW": 0, "inPowerW": 0,
          "chargeW": 0, "dischargeW": 0, "powerComponent": 0,
          "inputItems": [ {"id":"", "count":0}, ... ], "outputItems": [ ... ],
          "queue": [ {"id":"asm_gear", "count":2} ], "filter": 0
      } ]
  } ] }
```

- `nextId` при экспорте = max(id)+1 (внутренний `NextStructureId` приватный); при загрузке GRID/`InstallLoadedStructures`
  выставляют `NextStructureId = max(id)+1`.
- При импорте: блоки с неизвестным `def` пропускаются; перекрывающиеся блоки пропускаются; индексы пересобираются
  0..N-1; `CellToBlock` восстанавливается по `SizeCellsFor(def, gridKind)`; `inputItems`/`outputItems` дополняются до
  `Def.InputSlots`/`Def.OutputSlots`; `queue` принимает и `{id,count}`; для `inputItems`/`outputItems` также
  принимаются старые ключи `input`/`output`. Кватернионы нормализуются только при заметном отклонении от единицы
  (собственные снимки round-trip'ятся бит-в-бит). `requestedPowerW` пишется/читается через detection idiom
  (поле `FExoBlockInstance::RequestedPowerW` есть в `ExoConstructionTypes.h`).
- `ParseFile` отсутствующий файл → `false` (пустой мир); повреждённый JSON / нет массива `structures` → `false`;
  отдельные повреждённые/дублирующиеся элементы пропускаются, валидные сохраняются. `Load` = `ParseFile` +
  `InstallLoadedStructures`.

## 4. QA-команды (`UFUNCTION(Exec)` на `AExoPlayerController`)

| Команда | Назначение |
|---|---|
| `ExoConDemo` | Host/standalone: строит демо-базу в ~6.5 м перед игроком (мир, Big-сетка 1 м, 14 блоков, 16 ячеек): ряд `wood_wall` ×3 (X=0..2, Y=0), `battery_small` (4,0,0), `battery_large` (5,0,0), `stone_floor` ×2 (6..7,0,0); ряд Y=1: `container` (0,1,0) → `refiner` (1,1,0..2,1,0) → `conveyor` (3,1,0) → `assembler` (4,1,0..5,1,0) → `conveyor` (6,1,0) → `container` (7,1,0); `solar_panel` (4,0,1..5,0,1) на аккумуляторах. Все блоки ставятся реальными запросами `PlaceBlock` и 4 ударами `UpgradeBlock` (материалы списываются из инвентаря; предварительно выдаётся отладочный запас: plank 80, stick 20, stone 80, frame 48, iron_ingot 48, copper_ingot 48, wire 24, circuit 14, motor 10, gear 8, steel_plate 8). Игрок телепортируется на позицию 2.9 м в стороне от базы (все блоки в радиусе действия 600/700 см). После постройки: в `container_in` — iron_ore ×8, copper_ore ×6, gold_ore ×4; в обогатитель — iron_ore ×8; в очередь сборщика — `asm_gear` ×2 и `asm_wire` ×1 (рецепты через `ExoIndustry::RecipesProducing`); событие `StructureSync` для клиентов. В лог: `ExoConDemo: built structure #id with N blocks (...)`. |
| `ExoConInfo` | Логирует все структуры: id, владелец, доступ, сетка, origin, число блоков/готовых/функциональных, версию, агрегаты мощности, по каждому блоку — ячейку, прогресс, enabled, для функциональных: состояние, W, режим/заряд АКБ, рецепт/прогресс, очередь, инвентари, фильтр. Краткий итог в тост. |
| `ExoConPanel [sid] [block]` | QA: открыть панель управления (`sid < 0` — первая структура с готовым функциональным блоком, `0` — закрыть, `block < 0` — ближайший функциональный). |
| `ExoConBuild <blockId>` | QA: войти в режим строительства с блоком (`none`/пусто — выйти). |

Дополнительно для автоматизации (надёжнее, чем `-ExecCmds`, который срабатывает до создания PC):
`-ExoConDemo` — автоматически выполнить `ExoConDemo` после готовности мира; `-ExoConInfoAt=<sec>` — вывести
`ExoConInfo` через `<sec>` секунд после демо (или после старта, если без `-ExoConDemo`). `-ExecCmds="ExoConDemo"`
тоже поддержан: при недоступном мире команда ставится в очередь и выполняется из Tick (таймаут 60 с).

## 5. QA-прогон (окно 1920×1080, Medium, `SkipMenu=1`, `-ExoPerfLog`)

Логи: `Saved/Logs/ST5QA3.log` (свежий слот, `-ExoConDemo -ExoConInfoAt=32`), `Saved/Logs/ST5QA3_reload.log`
(повторный запуск слота `ST5QA3` без сброса, `-ExoConInfoAt=20`), ранее `ST5QA1*.log`.

### 5.1 Постройка демо-базы (`ST5QA3`, 20:44:46)

```
ExoConDemo: built structure #1 with 14 blocks (14 complete, 0 incomplete, 0 placement(s) rejected, 0 stalled)
  at origin (-40000, 19700, 2100), grid=Big; ore in refiner=iron_ore x8, container=iron_ore x8 + copper_ore x6 + gold_ore x4,
  assembler queue gear x2 + wire x1.
```
`Con: PlaceBlock created structure=1 'wood_wall' grid=0 align=1 ...`, 13 добавлений `PlaceBlock`, 14×4 = 56 успешных
`UpgradeBlock` (0->25->50->75->100), ни одного отказа.

### 5.2 Энергия и производство через 32 с (`ExoConInfo`, 20:45:18)

```
power: gen=489.1W use=25.0W charge=454.3W discharge=0.0W stored=3.8/2250.0Wh balance=9.8W
#3  battery_small  charge=0.7/250.0Wh  chg=80.0W
#4  battery_large  charge=3.1/2000.0Wh chg=374.3W
#8  refiner  state=Working in=25.0W request=1 powered=1 recipe=refine_copper 0.30/3.00s input=[copper_ore x2, gold_ore x4]
#10 assembler state=Idle input=[copper_ingot x1]
#12 container_out input=[gear x2, iron_ingot x6, wire x2]
#13 solar_panel out=489.1W
```
Солнечная панель (489.1 Вт) питает обогатитель (25 Вт) и заряжает оба аккумулятора (80 + 374.3 Вт), баланс +9.8 Вт.

Позже (панель управления, ~20:47–20:50): все руды переработаны (`container_in` 0/27), обогатитель `Нет сырья`,
сборщик `Ожидание` (очередь выполнена), `container_out` 5/27: `gear x2, iron_ingot x6, wire x2, copper_ingot x1,
gold_ingot x1` — предметы прошли по цепочке контейнер → обогатитель → труба → сборщик → труба → контейнер.

### 5.3 Скриншоты (мои, `Docs/Screenshots/stage5_*.png`)

| Файл | Содержимое |
|---|---|
| `stage5_demo_base.png` | демо-база: контейнер, обогатитель, большой/малый аккумуляторы, сборщик, труба, ряд деревянных стен, солнечная панель; HUD-подсказка `[F] Управление — Малый аккумулятор`, хотбар с авто-привязанными инструментами/едой |
| `stage5_control_panel_battery_small.png` | панель: малый аккумулятор (заряд 80 Вт, 0.9 %), сводка энергосистемы 489.1 Вт генерация / +9.8 Вт баланс |
| `stage5_control_panel_battery_large.png` | большой аккумулятор: заряд 399.3 Вт, режимы Авто/Только заряд/Только разряд, состояние «Заряд» |
| `stage5_control_panel_container_out.png` | контейнер 5/27 (gear x2, iron_ingot x6, wire x2, copper_ingot, gold_ingot), фильтр, инвентарь игрока |
| `stage5_control_panel_container_in.png` | входной контейнер 0/27 (руды переработаны) |
| `stage5_control_panel_refiner.png` | обогатитель: вход 0/6, выход 0/4, «Нет сырья», потребление 40 Вт |
| `stage5_control_panel_assembler.png` | сборщик: очередь пуста, рецепты (Шестерня, Проволока, Стальная пластина, Микросхема, Мотор), вход 2/8 (медь, золото) |
| `stage5_control_panel_conveyor.png` | конвейерная труба: секции 4, подключённые блоки (#7 Контейнер, #8 Обогатитель, #10 Сборщик, #12 Конвейер) |
| `stage5_inventory_items.png` | инвентарь: стартовый набор, верхний ряд хотбара (топор, кирка, киянка, ягоды, грибы) |
| `stage5_inventory_build.png` | вкладка «Строительство»: деревянные/каменные/функциональные блоки, стоимость, кнопка «Выбрать» |
| `stage5_inventory_craft.png` | вкладка «Крафт»: рецепты (доска, палка, каркас, блоки, гвоздь, кирка, топор, …) |
| `stage5_build_mode.png` | режим строительства из вкладки «Строительство»: призрак `wood_floor`, привязка к структуре (cell 3,0,0), панель подсказок клавиш |
| `stage5_reloaded.png` | мир после перезапуска: база восстановлена из `structures.exost` (вид от точки спавна) |

Скриншоты UI-агента по панели управления (в т.ч. `stage5_ui_panel_solar.png` — солнечная панель, закрепление
блока за хотбаром `stage5_ui_build_tab_hotbar_pinned.png`, `stage5_ui_hotbar_after_clear.png`) также лежат в
`Docs/Screenshots/`.

### 5.4 Сохранение и перезагрузка

- `Saved/WorldSaves/ST5QA3/structures.exost` записан (`structures=1`, 14 блоков, все `progress=100`, очереди и
  инвентари на момент сохранения).
- Повторный запуск слота `ST5QA3` (без `ResetSave`):
  `Con: LoadFromDisk structure=1 grid=0 blocks=14 owner=256 origin=40000,19700,2100`, `loaded=1 installed=1 nextId=2`.
  Через 20 с `ExoConInfo`: структура #1, 14 блоков (14 готовых, 9 функциональных), `gen=489.1W, use=25.0W,
  charge=454.3W, stored=2.5/2250Wh`; обогатитель `Working, powered=1, refine_iron 2.10/3.00s`; сборщик
  `queue=[asm_wire x1]`; `container_out`: `gear x2, iron_ingot x4` — симуляция продолжилась с восстановленного
  состояния (аккумуляторы заряжаются с 0, обогатитель перерабатывает восстановленную руду, очередь сборщика
  дорабатывается).

### 5.5 Производительность (`-ExoPerfLog`, 1920×1080, Medium, `viewScale=0.6`)

| Сцена | Средний FPS | Средний кадр | 1% low | p99 | GT / RT |
|---|---|---|---|---|---|
| Демо-база вблизи (игрок на позиции постройки), 20:45:30–20:52:00 (ST5QA3) | **96–97** (диапазон по 3-секундным окнам 95.9–97.3) | 10.3–10.4 мс | 79–83 FPS | ≤ 12.7 мс | ~3.5 / ~10.4 мс |
| После перезапуска, вид от спавна (база на отдалении), ST5QA3_reload | **106.6–106.9** | 9.36–9.38 мс | 89.7–95.0 FPS | ≤ 11.1 мс | ~2.7 / ~9.35 мс |

Цель ≥ 100 FPS: при виде от спавна выполняется (106+ FPS); вплотную к демо-базе средний FPS ~96–97 (недобор ~3 %),
ограничение — рендер-поток (~10.4 мс) при `viewScale=0.6`. Замеры сделаны на общем рабочем столе при параллельно
работающих процессах других агентов (в т.ч. старый процесс `ExoWorld.exe`), поэтому цифры ориентировочные.

## 6. Известные ограничения

- **Живой тест 2 клиентов (listen server + клиент) не проводился.** Сетевой контур реализован по контракту
  (`Server_ConRequest`, `Server_ConSyncRequest`, `Client_ReceiveConEvent`), сериализация/импорт `StructureSync`
  покрыты unit-round-trip'ом; реальный обмен по сети требует отдельного прогона на двух процессах.
- **Персистентность состояния симуляции.** `structures.exost` пишется при `bDirtySave` (мутации через запросы) с
  троттлингом 2 с. После демо файл сохраняется сразу после постройки; изменения, внесённые только симуляцией
  (заряд АКБ, прогресс машин, перемещение предметов) без последующих мутаций, могут не попасть в файл до следующей
  мутации/сохранения. При перезагрузке восстанавливается последнее сохранённое состояние, симуляция продолжается.
- **`ExoConDemo` для свежей площадки**: повторный запуск команды с той же позиции может получить отказ первого
  `PlaceBlock` (перекрытие с уже существующей структурой) — в лог пишется явный отказ; команда телепортирует
  локального игрока на позицию постройки и выдаёт отладочный запас материалов (QA-only).
- **Панель управления**: в списке слева 9 функциональных блоков (солнечная панель — последняя, требует прокрутки
  списка); в моём окне прокрутка колесом мыши не сработала, но UI-агент подтвердил доступ к панели солнечной
  панели (`stage5_ui_panel_solar.png`).
- **Ввод в `-game` окне**: консоль UE в окне управляется по `~` и зависит от раскладки (латиница вводилась через
  буфер обмена); для автоматизации добавлены `-ExoConDemo` и `-ExoConInfoAt=<sec>`.
- **Мультиагентная среда**: во время QA на общем рабочем столе параллельно работали другие агенты (окна, сборки,
  тесты), что вызывало периодические посторонние события ввода и блокировки сборки Live Coding; итоговые прогоны
  `ST5QA3`/`ST5QA3_reload` выполнены на чистом слоте без посторонних структур.

## 7. Файлы (Agent MP)

| Файл | Изменения |
|---|---|
| `Source/ExoWorld/Character/ExoPlayerController.h` | RPC-контракт Stage 5, `ExoConDemo`, `ExoConInfo`, `ExoConPanel`, `ExoConBuild`, состояние `TickConDemo` |
| `Source/ExoWorld/Character/ExoPlayerController.cpp` | реализации RPC, `ExoConDemo`/`ExoConInfo`/`ExoConPanel`/`ExoConBuild`, `TickConDemo` (очередь `-ExecCmds`, `-ExoConDemo`, `-ExoConInfoAt`), строки в `ExoHelp` |
| `Source/ExoWorld/Construction/ExoConstructionPersistence.cpp` | новый файл: JSON save/load/export/import, атомарная запись, устойчивость к повреждениям |
| `Source/ExoWorld/Construction/ExoConstructionPersistence.h` | `#include "Construction/ExoConstructionTypes.h"` (самодостаточность) |
| `Source/ExoWorld/Construction/ExoConstructionSubsystem.h` | аддитивный inline `InstallLoadedStructures` |
| `Source/ExoWorld/Stage4/ExoInventoryComponent.h/.cpp` | helper'ы слотов, `NotifyInventoryChanged`, `HotbarBlockIds`, `GetHotbarBlockId`, `Request/Server_AssignBlockHotbar`, `Request/Server_ClearHotbar`, `AutoAssignHotbarForSlot`, авто-правило в `GrantItem`/`Craft_Server`/`GrantStartingKit`/`LoadFromDisk`, `hotbarBlocks` в JSON |
| `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp` | блок «Stage 5: engineering (Agent MP)» в конце (наборы агентов + персистентность + инвентарь + хотбар) |
| `STAGE_5_AUDIT.md` | этот документ |
| `Docs/Screenshots/stage5_*.png` | скриншоты QA (демо-база, панель управления, инвентарь, режим строительства, перезагрузка) |
