# Stage 5.3 — Black Alder: дерево больше не поворачивается при первом ударе топором (Agent TREEFIX)

Отчёт по багу #3: «Когда я начинаю рубить дерево, после первого удара оно поворачивается в какую то
сторону — исправь это, чтобы дерево не меняло своего положения до рубки и после начала рубки».

## Симптом

До первого удара нетронутая ольха рисуется HISM-инстансом (`AExoTreeWorldActor`) с трансформом
`FTransform(FRotator(0, Yaw, 0), BasePos, Scale)`. На первом ударе инстанс заменяется полноценным
актором `AExoAlderActor` (тот же меш, тот же yaw/позиция/масштаб), появляется зарубка и запускается
косметический «тряс» (shake). Сразу после первого удара дерево визуально поворачивалось на новый
курс (обычно к мировому yaw = 0) и оставалось в нём навсегда, хотя позиция основания не менялась.

## Корневая причина

`AExoAlderActor::Tick` (ветка `bShaking`, `Source/ExoWorld/Trees/ExoAlderActor.cpp`):

```cpp
if (Root)
{
    Root->SetRelativeRotation(FQuat(ShakeAxis, AngleRad));   // старый код
}
...
Root->SetRelativeRotation(FRotator::ZeroRotator);            // конец shake — старый код
```

`Root` — это **корневой компонент актора** (`SetRootComponent(Root)`), а не промежуточный пивот.
У корневого компонента нет родителя, поэтому `SetRelativeRotation` эквивалентен `SetWorldRotation`:
он **перезаписывает трансформ актора целиком**, а не накладывает наклон поверх yaw дерева.

* На первом же тике shake (через ~16 мс после удара) мировой yaw дерева подменялся на `FQuat(ShakeAxis, AngleRad)` —
  то есть yaw = 0 плюс наклон ~1°.
* В конце shake (0.65 с) `Root->SetRelativeRotation(ZeroRotator)` оставлял дерево на мировом yaw = 0 навсегда.

Поэтому дерево с, например, spawn-yaw 137.5° после первого удара оказывалось повёрнутым на 137.5°
(«поворачивается в какую-то сторону»). Тот же путь выполнялся и для клиентского live-события
`FExoTreeNetEvent::Damage` (silent replay не запускает shake, поэтому у late-join всё было ровно).
Позиция основания (`BasePos`) при этом не менялась — только ориентация.

Комментарий в заголовке («the actor yaw is the tree yaw, so the root tilts correctly») был неверен:
относительный поворот корня не является «локальным поверх yaw актора».

## Исправление

`Source/ExoWorld/Trees/ExoTreeTypes.h` / `ExoTreeMath.cpp` — чистые помощники (покрыты selftest):

* `ExoTreeMath::StandingRotation(YawDeg)` — rest-поворот стоящего дерева: только yaw, pitch = roll = 0
  (ровно трансформ HISM-инстанса).
* `ExoTreeMath::StandingTiltedRotation(YawDeg, LocalAxis, AngleRad)` — `Q_yaw * Q_tilt(LocalAxis, Angle)`:
  наклон накладывается в локальной системе дерева; при `Angle == 0` возвращается ровно `StandingRotation`
  (spawn-поворот). Вращения вокруг мировой Z нет.
* `ExoTreeMath::StandingShakeAxisLocal(YawDeg, HitYawWorldDeg)` — локальная горизонтальная ось,
  положительный наклон вокруг которой отклоняет верхушку **от** атакующего.

`Source/ExoWorld/Trees/ExoAlderActor.h/.cpp`:

* `ApplyStandingPose(Rot)` / `RestoreStandingPose()` — единственный способ записать позу стоящего
  дерева: полный `SetActorLocationAndRotation(BasePos, Rot)` (никогда не `Root->SetRelativeRotation`).
* `Tick` (shake): `ApplyStandingPose(StandingTiltedRotation(TreeYawDeg, ShakeAxis, AngleRad))`.
  В конце shake — `RestoreStandingPose()` (точный spawn-трансформ: `BasePos`, yaw дерева, pitch = roll = 0).
  Амплитуда ограничена 0.35..1.2° (было 0.4..2.2°), длительность 0.65 с — чисто визуальный,
  временный и полностью возвращающийся к исходной позе наклон.
* `InitStanding` — ставит актор сразу в rest-позу через `ApplyStandingPose(GetStandingRestRotation())`;
  убрано лишнее `Root->SetRelativeRotation(ZeroRotator)`.
* `BeginFalling` / `SnapFelled` / `FinishFall` — убраны вызовы `Root->SetRelativeRotation(ZeroRotator)`
  (они были избыточны и являлись источником прошлого бага «срубленное дерево возвращается в spawn-позу»);
  поза падения/лежачего бревна, как и раньше, задаётся целиком через `SetActorLocationAndRotation`.
* Логи `LogExoWorld` (Log):
  `Black Alder #<id> pose[standing-rest]: loc=(...) rot=(...) meshScale=... restYaw=... restLoc=(...) shaking=...`,
  `... hit shake start: restYaw=... axisLocal=(...) amp=... duration=...`,
  `... pose[shake-end]: ...` — QA может сравнить трансформ до удара и после shake.

Итог: до рубки (HISM), сразу после первого удара (актор, `pose[standing-rest]`) и после окончания
shake (`pose[shake-end]`) мировая позиция и yaw дерева совпадают; меняется только наклон ≤ 1.2° на
время 0.65 с (затухающий, возвращается точно в rest). Срубание (`BeginFalling` → `FinishFall`) и
сбор лежачего бревна не затронуты логикой shake и работают как в Stage 4.

## Автотесты

`Tests/ExoSelfTestCommandlet.cpp`, блок «Stage 5.3 tree pose» в самом конце:

* rest-поворот равен `FRotator(0, Normalize(Yaw), 0)` (pitch/roll = 0) для yaw {0, 37, 90, 137.5, -122, 211};
* нулевой наклон возвращает ровно spawn-трансформ (локация, yaw, pitch/roll = 0);
* наклон при 1° является чисто локальным (`Q_yaw^-1 * Q_world == FQuat(LocalAxis, 1°)`), т.е. не
  подменяет yaw и не крутит дерево вокруг мировой Z;
* положительный наклон отклоняет верхушку от атакующего (для 5 сторон удара);
* симуляция всего 0.65-секундного shake (та же огибающая, что в `Tick`): горизонтальный курс
  дерева на каждом сэмпле отличается от spawn-yaw меньше чем на 0.05°, а конечная поза бит-в-бит
  равна spawn-трансформу;
* регрессия: старый путь для yaw 137.5° даёт yaw 0 (ошибка 137.5°), исправленный — 0°.

## QA-проверка

### Сборка

* `Build.bat ExoWorldEditor Win64 Development -Project=ExoWorld.uproject -WaitMutex -FromMsBuild` (UE 5.9, `UE_SDKS_ROOT=D:\BuildTools`):
  **Result: Succeeded**. (Первые попытки падали на чужих файлах в `Construction/` и `Water/` — другие агенты
  правили их параллельно; после их исправления сборка прошла, повторная проверка — `0 action(s)`, Succeeded.)
* Изменённые файлы: `Source/ExoWorld/Trees/ExoTreeTypes.h`, `Source/ExoWorld/Trees/ExoTreeMath.cpp`,
  `Source/ExoWorld/Trees/ExoAlderActor.h`, `Source/ExoWorld/Trees/ExoAlderActor.cpp`,
  `Source/ExoWorld/Tests/ExoSelfTestCommandlet.cpp`, этот документ, скриншоты `Docs/Screenshots/stage53_tree_*.png`.

### Selftest (`UnrealEditor-Cmd.exe ExoWorld.uproject -run=ExoSelfTest -unattended -nop4 -nosplash -stdout -FullStdOutLogOutput`)

* Итог прогона: **`=== Self-test finished: 425 checks, 5 failures ===`**.
* Все 5 падений — чужие, Stage 5.3 Water (в работе у другого агента): `Stage 5.3 rivers net: client mirror ...`
  и 4 × `Stage 5.3 watertight: ...`. Ни одного падения в tree-проверках: все 10 проверок `Stage 4 trees` — PASS.
* Новая проверка (PASS):
  `Stage 5.3 tree pose: standing rest == spawn rotation (yaw only, pitch/roll 0), zero tilt returns the spawn transform exactly, hit-shake tilt is local (Q_yaw*Q_tilt, never spins about world Z: max heading drift 0.0032 deg over 6 yaws x 5 hit sides), tips the top away from the attacker, and the post-shake pose equals the spawn pose (old path turned a yaw 137.5 deg tree to yaw 0: 137.5 deg error, fixed: 0.0000 deg)`.

### Окно 1: автоматический `ExoAxeTest` (слот `QA53Tree`, seed 12346, Quality=Medium, 1920×1080)

Запуск: `UnrealEditor.exe ExoWorld.uproject "/Game/Maps/ExoWorld?SaveSlot=QA53Tree&ResetSave=1&SkipMenu=1&Quality=Medium" -game -windowed -ResX=1920 -ResY=1080 -WinX=20 -WinY=20 -nosplash -abslog=... -ExecCmds="Exo.UI.QAScript 'wait 16; exec ExoAxeTest'"`.

Скриншоты (одна камера, до/после первого удара и после падения):
`Docs/Screenshots/stage53_tree_axetest_before.png`, `stage53_tree_axetest_after_first_hit.png`, `stage53_tree_axetest_felled.png`.
На паре before/after кадр совпадает по всем деревьям (цель — `Sapling_03` yaw 60.306°, HUD 100% → 26%, внизу щепки), дерево не повёрнуто.

Ключевые строки лога (`qa53_tree.log`):

```
ExoAxeTest: target Sapling_03 #71e469 hp 34/34 height 223 cm, trunk radius 3 cm, standing 173 cm in front of it.
ExoAxeTest: hit 1 -> #71e469 hp 34, ...
Black Alder #a291d8453f71e469 pose[standing-rest]: loc=(-40721.91, 19062.70, 1831.29) rot=(pitch 0.000, yaw 60.306, roll -0.000) meshScale=1.234 restYaw=60.306 restLoc=(-40721.91, 19062.70, 1831.29) shaking=0.
Black Alder #a291d8453f71e469 hit shake start: restYaw=60.306 axisLocal=(-0.635, -0.772, 0.000) amp=1.20 deg duration=0.65 s.
Black Alder hit Sapling_03 #a291d8453f71e469 by ExoPlayerController_0: hp 9/34 stage=3 hitZ=105 hitYaw=21.
Black Alder #a291d8453f71e469 pose[shake-end]: loc=(-40721.91, 19062.70, 1831.29) rot=(pitch 0.000, yaw 60.306, roll -0.000) meshScale=1.234 restYaw=60.306 restLoc=(-40721.91, 19062.70, 1831.29) shaking=0.
...
Felled Black Alder Sapling_03 #a291d8453f71e469 by ExoPlayerController_0: hp=9 dmg=25 hitZ=105 fallYaw=-159 rest=(-40719,19064,1828) wood_log +2, F-harvest logs=1.
Black Alder #a291d8453f71e469 settled at rest (-40719, 19064, 1828) theta 83.1 deg after 1.50 s.
ExoAxeTest: PASS Black Alder Sapling_03 #71e469 felled after 2 hit(s) in 3.46 s; rest=(-40719.1, 19063.8, 1827.9) fallYaw -159.1; wood_log granted total 2 (last yield 2).
```

`pose[standing-rest]` (сразу после первого удара / спавна актора) и `pose[shake-end]` (после 0.65 с shake)
совпадают до сотых: `loc=(-40721.91, 19062.70, 1831.29)`, `rot=(0.000, 60.306, 0.000)`, `meshScale=1.234`.
Падение и settle работают (`theta 83.1 deg after 1.50 s`, `wood_log +2`, logs=1).

### Окно 2: реальный удар ЛКМ по взрослому дереву (слот `QA53TreeD`, seed 12346)

Сценарий без `ExoAxeTest`: `ExoTeleport -40561 19124`, игрок пешком подходит к `Field_03`
`#b1aab7f06695e0fd` (spawn yaw 39.703°, scale 1.138) и бьёт настоящим ЛКМ (Win32 `mouse_event`), без
подмены хитпоинта.

Скриншоты (одна камера, до и после **первого** реального удара):
`Docs/Screenshots/stage53_tree_before_hit.png` (HUD «Ольха чёрная 100%», ЛКМ «Срубить») и
`stage53_tree_after_first_hit.png` (HUD «Ольха чёрная 71%», в стволе появилась зарубка). Силуэт ствола,
его правый контур и фон (деревья, кусты, тени) совпадают пиксель-в-пиксель по положению — дерево не
повернулось; изменились только HUD, зарубка и взмах топора.

Ключевые строки лога (`qa53_tree_real2.log`):

```
Black Alder #b1aab7f06695e0fd pose[standing-rest]: loc=(-39496.22, 19948.04, 2039.01) rot=(pitch 0.000, yaw 39.703, roll -0.000) meshScale=1.138 restYaw=39.703 restLoc=(-39496.22, 19948.04, 2039.01) shaking=0.
Black Alder #b1aab7f06695e0fd hit shake start: restYaw=39.703 axisLocal=(0.699, 0.715, 0.000) amp=1.20 deg duration=0.65 s.
Black Alder hit Field_03 #b1aab7f06695e0fd by ExoPlayerController_0: hp 84/118 stage=2 hitZ=165 hitYaw=175.
Black Alder #b1aab7f06695e0fd pose[shake-end]: loc=(-39496.22, 19948.04, 2039.01) rot=(pitch 0.000, yaw 39.703, roll -0.000) meshScale=1.138 restYaw=39.703 restLoc=(-39496.22, 19948.04, 2039.01) shaking=0.
```

Первый прогон реального пути (`QA53TreeC`, лог `qa53_tree_real_run1.log`) — то же дерево
`Field_03`, доведённое до падения: 4 удара ЛКМ (118 → 84 → 50 → 16 → 0 hp), у каждой позы `standing-rest`
и после каждого shake `loc=(-39496.22, 19948.04, 2039.01)`, `rot=(0.000, 39.703, 0.000)`; затем

```
Felled Black Alder Field_03 #b1aab7f06695e0fd by ExoPlayerController_0: hp=16 dmg=34 hitZ=80 fallYaw=30 rest=(-39525,19932,2062) wood_log +6, F-harvest logs=4.
Black Alder #b1aab7f06695e0fd settled at rest (-39525, 19932, 2062) theta 83.9 deg after 2.70 s.
Black Alder #b1aab7f06695e0fd harvested by ExoPlayerController_0: wood_log +1, stick +1, logs left 3/4.
```

Скриншоты этого прогона: `stage53_tree_real_before_hit.png`, `stage53_tree_real_after_hit.png`
(2-й удар: 71% → 42%), `stage53_tree_real_felled.png` (срубленное дерево лежит), `stage53_tree_felled.png`
(срубленный саженец из `ExoAxeTest`). Сбор бревна клавишей F реальным вводом сработал (`logs left 3/4`).

## Ограничения

* Косметический hit-shake сохранён (как в Stage 4): кратковременный наклон ≤ 1.2° на 0.65 с вокруг
  основания, строго в локальной системе дерева; в конце возвращается точно в spawn-позу. Позиция
  основания не меняется никогда. Если нужно полностью убрать и наклон — достаточно `ShakeAmplitudeDeg = 0`.
* При передаче HISM → `AExoAlderActor` трансформ идентичен, но меш переключается с HISM-LOD на
  StaticMeshComponent-LOD — это прежнее поведение Stage 4 (может слегка меняться детализация/куллинг
  вдалеке), к позе отношения не имеет.
* Анимация падения, как и раньше, стартует из вертикального положения в мировой системе координат
  (`ComputeFallPose` по `FallYaw`); spawn-yaw дерева в падении не участвует. Проверено: падение и
  settle (`theta 83.9° after 2.70 s`) и F-сбор работают.
* Проверка выполнена в standalone (один процесс). Сетевой live-клиент идёт по тому же коду
  (`SyncActorForTree` → `InitStanding` → `StartShake`/`Tick`), но в двухпроцессном прогоне не наблюдался.
* Общий `ExoSelfTest` на момент прогона: 425 проверок, 5 падений — все 5 в `Stage 5.3 rivers net` /
  `watertight` (файлы `Water/*`, другой агент, вне зоны TREEFIX). Tree-проверки: 10/10 Stage 4 + 1/1
  Stage 5.3 tree pose — PASS.

