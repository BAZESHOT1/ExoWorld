# Stage 5.6 — Manual pickup fix: F takes ONE item, Shift+F takes ALL (Agent PICKUP-FIX)

Причина: после Stage 5.5 ручной `F` забирал весь стак предмета (`Pickup_Server` брал `min(Count, GMaxPickupCount)`),
весь пучок палок (`ServerPickupStickPile`) и все брёвна ствола (`Server_RequestTreeHarvest` → `ServerHarvestLogsAll`).

Теперь **F без Shift** берёт ровно **1** предмет / **1** бревно / **1** палку, а **Shift+F** (зажат `LeftShift` или
`RightShift` в момент нажатия `F`) — **всё**. Автоподбор (задержка 1 с, радиус 160 см, магнитный подлёт,
`AExoItemPickupActor::Tick` → `Pickup_Server(this)` с дефолтным `bAll = true`) не изменён и по-прежнему забирает
весь стак.

## Семантика

| Цель (`EExoInteractKind`) | F (без Shift) | Shift+F |
|---|---|---|
| Стак предмета `AExoItemPickupActor` (`Pickup`) | `Pickup_Server(Pickup, false)`: `GrantItem ×1`, `Count -= 1`, `SetCountServer(Count-1)`, актёр остаётся с остатком; при полном инвентаре — ничего не происходит, стак не тронут; фид `+1 Item`; лог `Granted pickup: <id> x1 ... (mode=single)` | `Pickup_Server(Pickup, true)`: весь стак (`min(Count, 9999)`), как раньше; фид `+N Item`; `(mode=all)` |
| Срубленный ствол `HarvestLog` | `ServerHarvestLog(PC, TreeId)`: 1 `wood_log` + 1..2 `stick` (детерминированно), `LogsRemaining -= 1`, ствол остаётся; при 0 — ствол исчезает, спавнится пучок палок | `ServerHarvestLogsAll(PC, TreeId)`: все оставшиеся брёвна + палки, как раньше (частичный забор при переполнении инвентаря) |
| Пучок палок `AExoStickPileActor` (`Pickup`) | `ServerPickupStickPile(PC, TreeId, false)`: `stick +1`, `Pile->SetStickCountServer(N-1)`, пучок остаётся (визуал перестраивается); при полном инвентаре — отказ, пучок не тронут; при N==1 — пучок лутается/удаляется | `ServerPickupStickPile(PC, TreeId, true)`: все палки пучка, `bPileLooted = true`, актёр удаляется, как раньше |
| Автоподбор (`AExoItemPickupActor::Tick`) | — | Всегда весь стак (`bAll = true` по умолчанию), без изменений |

Чистое правило вынесено в `Source/ExoWorld/Stage4/ExoPickupRules.h`:
`ExoPickups::ShouldPickupAll(bool bShiftHeld)` и `ExoPickups::IsPickupAllModifierHeld(bool bLeftShift, bool bRightShift)`
(`LeftShift || RightShift` → `ShouldPickupAll`).

## Подсказки (`ExoInteraction::Compute`, RU/EN через `EXOLOC`)

`Compute` каждый кадр читает `PC->IsInputKeyDown(EKeys::LeftShift) || PC->IsInputKeyDown(EKeys::RightShift)`.

| Цель | F | Shift+F |
|---|---|---|
| Предмет (напр. Почва ×3) | Key `F`, Action «Подобрать» / "Pick up", Target «Почва», Sub `×3` → `[F] Подобрать · Почва ×3` | Key `Shift+F`, Action «Забрать всё» / "Take all", Target «Почва», Sub `×3` → `[Shift+F] Забрать всё · Почва ×3` |
| Ствол | Key `F`, Action «Забрать бревно» / "Take log", Target «Ольха чёрная», Sub `брёвна N/M` / `logs N/M` | Key `Shift+F`, Action «Забрать всё» / "Take all", Sub `брёвна N/M` |
| Пучок палок | Key `F`, Action «Подобрать» / "Pick up", Target «Палка», Sub `×N` | Key `Shift+F`, Action «Забрать все» / "Take all", Target «Палка», Sub `×N` |

Строка HUD (`SExoHud::UpdatePromptState`) не менялась: для `Pickup`/`HarvestLog` она берёт `Info.Action` и
`Info.KeyLabel` из `ExoInteraction::Compute`, поэтому новые подписи и бейдж `Shift+F` отображаются без правок UI.

## Поток нажатия F

* Биндинг `EKeys::F` (`ExoPlayerController.cpp:204`) → `AExoPlayerController::HandleUIInteract()` →
  `ExoInteraction::Execute(this)`.
* `ExoInteraction::Execute(PC)` читает Shift в момент нажатия и вызывает `Execute(PC, bAll)`.
* `Execute(PC, bool bAll)` (явный вариант для QA/демо) маршрутизирует:
  * предмет → `Inventory->RequestPickup(Pickup, bAll)`;
  * пучок палок → `Trees->RequestPickupStickPile(PC, TreeId, bAll)`;
  * ствол → хост: `ServerHarvestLogsAll` / `ServerHarvestLog`; клиент: `Trees->RequestHarvestLog(PC, TreeId, bAll)` →
    `Server_RequestTreeHarvest(TreeId, bAll)` → на сервере `ServerHarvestLogsAll` / `ServerHarvestLog`.
* `E`-клавиша и прочие взаимодействия (`UseBlock`, `SitSeat`, `PickRock`, `Drink`, `UpgradeBlock`) не тронуты.

## Изменённые сигнатуры / RPC

| Файл | Было | Стало |
|---|---|---|
| `Stage4/ExoInventoryComponent.h/.cpp` | `bool Pickup_Server(AExoItemPickupActor* Pickup)` | `bool Pickup_Server(AExoItemPickupActor* Pickup, bool bAll = true)` |
| | `void Server_Pickup(AActor* PickupActor)` (Server RPC) | `void Server_Pickup(AActor* PickupActor, bool bAll)` (Server RPC) |
| | `void RequestPickup(AExoItemPickupActor* Pickup)` | `void RequestPickup(AExoItemPickupActor* Pickup, bool bAll = true)` |
| `Stage4/ExoInteraction.h/.cpp` | `bool Execute(AExoPlayerController* PC)` | `bool Execute(AExoPlayerController* PC)` (читает Shift) + перегрузка `bool Execute(AExoPlayerController* PC, bool bAll)` |
| `Trees/ExoTreeSubsystem.h/.cpp` | `void RequestHarvestLog(PC, uint64 TreeId)` | `void RequestHarvestLog(PC, uint64 TreeId, bool bAll = false)` |
| | `void RequestPickupStickPile(PC, uint64 TreeId)` | `void RequestPickupStickPile(PC, uint64 TreeId, bool bAll = true)` |
| | `bool ServerPickupStickPile(PC, uint64 TreeId)` | `bool ServerPickupStickPile(PC, uint64 TreeId, bool bAll = true)` |
| `Trees/ExoStickPileActor.h/.cpp` | — | `void SetStickCountServer(int32 NewCount)` (уменьшает `StickCount`, перестраивает визуал, при ≤0 лутает/удаляет) |
| `Character/ExoPlayerController.h/.cpp` | `Server_RequestTreeHarvest(uint64 TreeId)` (RPC WithValidation) | `Server_RequestTreeHarvest(uint64 TreeId, bool bAll)` (RPC WithValidation) |
| | `Server_RequestStickPilePickup(uint64 TreeId)` (RPC WithValidation) | `Server_RequestStickPilePickup(uint64 TreeId, bool bAll)` (RPC WithValidation) |

Дефолты `bAll = true` в `Pickup_Server` / `RequestPickup` / `RequestPickupStickPile` / `ServerPickupStickPile` и
`bAll = false` в `RequestHarvestLog` сохраняют прежнее поведение для прочих вызовов (автоподбор, старые QA-хуки).

## QA-хуки

* `ExoTreeTakeAllTest` (`ExoPlayerController.cpp`): теперь вызывает `ExoInteraction::Execute(this, true)` для ствола и
  для пучка палок (явная семантика Shift+F — «забрать всё»); проверка промпта стала нейтральной к модификатору
  (проверяет `HarvestLog` + непустой `Action`). Обычный `Execute(this)` в `ExoBaseUsePanel` / `ExoLooseRocksTest`
  работает как раньше (UseBlock / PickRock не зависят от `bAll`).
* `ExoPickups::SelfTests` (`Stage4/ExoPickupsSelfTest.cpp`): добавлена проверка
  «Stage 5.6 pickups: F (no Shift) takes one item, Shift+F (LeftShift or RightShift) takes all».

## Проверка

* Editor build (`ExoWorldEditor Win64 Development`) — **Succeeded** (первая попытка упала на незавершённых правках
  другого агента в `UI/SExoMainMenu.cpp`; повторная сборка после их фикса — `Result: Succeeded`, `Target is up to date`).
* Headless `ExoSelfTest` — **586 checks, 0 failures** (exit 0), включая новый чек Stage 5.6 pickups.
* Оконный/игровой рантайм не запускался (у пользователя может быть запущена игра); ручной F / Shift+F в HUD и на
  клиенте по сети не проверялись вживую.

## Ограничения / непроверенное

* Количество оставшихся палок в пучке не персистится (`FExoTreeMod` хранит только `bPileLooted`): после
  перезагрузки/стриминга частично разобранный пучок восстановится с полным `TreeSubStickPileCount` (3) — это
  согласуется с прежним поведением (раньше персистился только факт лутания), но частичный остаток теряется.
* Сетевой путь клиента (`Server_Pickup(..., bAll)`, `Server_RequestTreeHarvest(..., bAll)`,
  `Server_RequestStickPilePickup(..., bAll)`) проверен только сборкой, не в живом клиенте.
* `Server_RequestTreeHarvest_Validate` / `Server_RequestStickPilePickup_Validate` принимают `bAll` и валидируют
  только `TreeId != 0` (как и раньше); серверная авторитетность/дальность/кулдаун проверяются в `UExoTreeSubsystem`.
* Промпт HUD при зажатии/отпускании Shift обновляется на следующем кадре (опрос `IsInputKeyDown` в `Compute`).
* `RequestPickupStickPile` не имеет rate-limit (как и до правки), но одиночный F по пучку теперь расходует палки
  по одной (`SetStickCountServer`), поэтому удерживаемая/спам-клавиша доберёт пучок по одной палке за нажатие.
