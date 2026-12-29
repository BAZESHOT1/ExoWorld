# Stage 5.8 — Лаунчер: внешний вид, установщик, автообновление лаунчера

Дата: 2026-12-29. Область: `Launcher/*`, `Scripts/release/*` (make_release, publish_release, тесты), этот документ.
Игровой код (`Source/*`, `Config/*`, `Content/*`) и прочие документы не изменялись.

## Итог

| Артефакт | Размер | SHA-256 |
|---|---|---|
| `Launcher/ExoWorldLauncher.exe` (v0.10.3) | 239 616 байт | `bb3486d14937313eb02183a5626cb2fad4d69892131de48541b2ebf4285553c9` |
| `Launcher/ExoWorldLauncherSetup.exe` (v0.10.3, внутри лаунчер + иконка) | 577 024 байт | `55b4104ee977a01e854c28f59a819ad5f5005160b897d30a2ffba5c02bef8dc6` |
| `Launcher/ExoWorldLauncher.ico` | 138 536 байт | 9 размеров: 16, 20, 24, 32, 40, 48, 64, 128 (DIB) + 256 (PNG) |

Оба exe: .NET Framework 4.8, C# 5 (`csc.exe` 4.0.30319), `FileVersion`/`ProductVersion` = `0.10.3`,
`Company` = `ExoWorld Project`, встроенный манифест (`asInvoker`, `dpiAware=true`, Common Controls 6) и иконка.

Новые/изменённые файлы:

- `Launcher/ExoWorldLauncher.cs` (переписан UI + добавлено самообновление; `UpdateService` по установке игры сохранён,
  добавлены поля прогресса, двуязычные сообщения и URL-оверрайд для тестов);
- `Launcher/ExoWorldLauncherSetup.cs` (новый: per-user установщик/деинсталлятор);
- `Launcher/IconGen.cs`, `Launcher/make_icon.ps1`, `Launcher/app.manifest`, `Launcher/ExoWorldLauncher.ico` (новые);
- `Launcher/build_launcher.ps1` (собирает оба exe, генерирует `EmbeddedInfo` с размером/SHA-256 лаунчера, `-LauncherOnly`, `-Out`, `-Define`);
- `Launcher/README.md` (обновлён);
- `Scripts/release/make_release.ps1` (новые поля манифеста, копирование установщика, `-InstallerExe`);
- `Scripts/release/publish_release.ps1` (ассет `ExoWorldLauncherSetup.exe`);
- `Scripts/release/test_launcher_update.py` (новый), `Scripts/release/test_installer.py` (новый),
  `Scripts/release/test_launcher_ui.py` (переписан под новый exe и локальный манифест);
- `Docs/Screenshots/stage58_launcher_{fresh,latest,update,en,banner}.png`, `stage58_setup_{install,done,uninstall_confirm,uninstalled}.png`;
- `Docs/STAGE_5_8_LAUNCHER.md` (этот файл).

## 1. Лаунчер: внешний вид и проработанность

Один самодостаточный WinForms exe, тёмное стекло + оранжевый ExoWorld, всё оформление — кастомная отрисовка GDI+
(без внешних библиотек):

- **Окно**: безрамочное, скруглённые углы (Region), изменение размера за края (`WM_NCHITTEST`), минимальный размер
  900×712 логических px, запоминание позиции/размера, плавное появление (Opacity 0→1 за ~0.25 с), `Esc` — отмена
  загрузки или закрытие, подтверждение закрытия во время установки. Высокое DPI: `SetProcessDPIAware()` + единый
  масштаб `Ui.Scale` (раскладка и шрифты в дизайн-px, отрисованы через `ScaleTransform`).
- **Шапка**: логотип-вектор, название, переключатель `RU | EN`, кнопки «—» / «✕» с hover; перетаскивание за шапку.
- **Hero**: крупный логотип `EXO`/`WORLD`, подзаголовок, бейджи «ИГРА vX» / «ЛАУНЧЕР vX» (оба из манифеста/установки),
  векторная планета с кольцом, звёзды и сетка точек.
- **Баннер обновления лаунчера** (появляется только при наличии новой версии в манифесте): иконка, текст состояния,
  кнопка «Обновить лаунчер» / «Перезапустить» / «Повторить», микропрогресс при загрузке.
- **Карточка статуса**: цветной pill-индикатор состояния (`ПРОВЕРКА ОБНОВЛЕНИЙ`, `ИГРА НЕ УСТАНОВЛЕНА`, `ДОСТУПНО
  ОБНОВЛЕНИЕ`, `УСТАНОВЛЕНА АКТУАЛЬНАЯ ВЕРСИЯ`, `ЗАГРУЗКА`, `ПРОВЕРКА ЦЕЛОСТНОСТИ`, `РАСПАКОВКА И УСТАНОВКА`,
  `ГОТОВО`, `ОШИБКА`, `НЕТ СВЯЗИ С GITHUB`) с пульсацией во время работы; плитки «Установлено» / «На GitHub»;
  двухстрочное сообщение; прогресс-бар (градиент, шиммер, indeterministic-бегунок) + строка «12.3 / 92.4 МБ ·
  5.1 МБ/с · осталось 0:15» и процент.
- **Карточка папки установки**: путь, кнопка «Обзор…», строка «Свободно на диске C: … ГБ · требуется ~… ГБ»
  (краснеет при нехватке).
- **Карточка опций**: «Запустить игру после установки», «Автообновление лаунчера» (сохраняется в `config.txt`).
- **Карточка «Что нового»**: заголовок с версией, прокручиваемый текст `notes`/`releaseNotes` из манифеста (или
  описание возможностей), тёмный скроллбар (`SetWindowTheme("DarkMode_Explorer")`, best-effort).
- **Кнопки**: оранжевая primary с градиентом, свечением при наведении, pressed-состоянием и векторной иконкой
  (стрелка вниз/вверх, play, refresh, retry, check); ghost-кнопки «Играть», «Проверить обновления», «Обзор…»;
  danger-кнопка «Отмена»; анимация hover через таймер (15 мс).
- **Футер**: `ExoWorld Launcher v0.10.3 · Windows 10/11 x64 · github.com/BAZESHOT1/ExoWorld`, ссылки «README ↗» и
  «Релизы GitHub ↗» (открываются в браузере).
- **Язык**: RU по умолчанию, EN для не-русской локали; переключатель в шапке, выбор хранится в `config.txt`.
- **Состояния/логика**: вся прежняя фоновая логика сохранена (проверка `latest.json`, авто-ретрай 404/сети каждые 5 с
  до 10 мин, установка/обновление, отмена, проверка свободного места, запуск `ExoWorld.exe` без аргументов). Никаких
  обращений к контролам из фоновых потоков — только `BeginInvoke`.
- **Совместимость**: `--install-dir`, `--check-only`, `--selftest-update` работают как раньше; добавлены `--version`,
  `--version-out`, `--self-update`, `--manifest=`, `--data-dir`, `--lang`, `--updated` и env-переменные для тестов.

## 2. Установщик `ExoWorldLauncherSetup.exe`

Собственный per-user установщик/деинсталлятор (WinForms, один exe), UI в стиле лаунчера (680×460).

- **Встроенные ресурсы**: `ExoWorldLauncher.Embedded.exe`, `ExoWorldLauncher.Embedded.ico`; при сборке генерируется
  `EmbeddedInfo` (размер и SHA-256 лаунчера). Перед установкой встроенный лаунчер проверяется по размеру и SHA-256.
- **UI**: установка (путь + «Обзор…», 3 чекбокса — ярлык на рабочем столе, ярлык в меню «Пуск», запуск после установки;
  все включены по умолчанию; свободное место; «Установить»/«Отмена») → прогресс (этапы + процент) → «Готово»
  (список действий, «Запустить ExoWorld Launcher», «Готово»/«Открыть папку») → ошибка («Повторить»/«Закрыть», путь к
  журналу). Режим `/uninstall` без `/S`: подтверждение → прогресс → «ExoWorld Launcher удалён».
- **Установка**: `%LOCALAPPDATA%\Programs\ExoWorld Launcher` (по умолчанию) → `ExoWorldLauncher.exe` (через `.tmp` +
  `File.Replace`/переименование), `Uninstall.exe` (копия установщика), ярлыки `ExoWorld Launcher.lnk` на рабочем столе
  и в `%APPDATA%\Microsoft\Windows\Start Menu\Programs` (COM `WScript.Shell`: TargetPath, WorkingDirectory,
  IconLocation=`<exe>,0`, Description), запись в реестре `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\ExoWorldLauncher`
  (`DisplayName`, `DisplayVersion=0.10.3`, `Publisher=ExoWorld Project`, `InstallLocation`, `DisplayIcon`,
  `UninstallString`/`QuietUninstallString`, `EstimatedSize` DWORD, `NoModify=1`, `NoRepair=1`, `InstallDate`,
  `URLInfoAbout`, `Comments`). Повторная установка = upgrade (перезапись файлов, ярлыков, реестра).
- **Запущенный лаунчер**: определяется по процессам `ExoWorldLauncher` с `MainModule.FileName` == `<dir>\ExoWorldLauncher.exe`
  (лаунчеры из других папок не трогаются). UI — вопрос «Закрыть его и продолжить установку?» → `CloseMainWindow` (при
  необходимости Kill после согласия); silent — только вежливое закрытие (5 с), иначе ошибка и код 1 (плюс флаг
  `/forceclose`).
- **Удаление**: закрывает запущенный лаунчер из папки установки; удаляет только «свои» ярлыки (TargetPath внутри папки
  установки; чужие ярлыки с тем же именем остаются); удаляет ключ реестра; удаляет файлы (запущенный из папки
  установки `Uninstall.exe` удаляет всё, кроме себя, и планирует `cmd /c ping … & rd /s /q "<dir>"`; внешний
  `ExoWorldLauncherSetup.exe /uninstall` удаляет папку сразу).
- **Флаги**: `/S`|`/silent`, `/DIR=<path>`|`/D=<path>`, `/nodesktop`, `/nostartmenu`, `/nolaunch`, `/launch`,
  `/uninstall`, `/forceclose`, `/help`; тестовые переопределения `/desktop=<dir>`, `/startmenu=<dir>`, `/regkey=<subkey>`.
  Коды возврата 0/1. Журнал: `%TEMP%\exoworld_launcher_setup.log`.
- **Сборка**: `Launcher/build_launcher.ps1` (чистый ASCII) — собирает лаунчер, затем установщик; `make_icon.ps1` +
  `IconGen.cs` генерируют `ExoWorldLauncher.ico`. Временных артефактов в репозитории не остаётся.

## 3. Самообновление лаунчера

- **Манифест**: `latest.json` дополнен полями `launcherVersion`, `launcherSha256`, `launcherSize`, `installerVersion`,
  `installerSha256`, `installerSize`, `releaseNotes` (дубль `notes`). Существующие поля не изменены. Значения читаются
  из `FileVersion` exe и SHA-256 файлов в `make_release.ps1`.
- **Проверка при запуске**: в фоне, параллельно с проверкой игры, читается тот же `latest.json` (в т.ч.
  `EXO_LAUNCHER_MANIFEST_URL` / `--manifest=`); URL exe — `каталог latest.json + ExoWorldLauncher.exe` (или
  `launcherUrl` из манифеста). Старый манифест без `launcherVersion` — молча пропускается. Сравнение версий —
  числовое, поэтому циклов «обновился → снова обновился» нет.
- **Поведение**: автообновление включено (по умолчанию) — баннер с прогрессом, фоновая загрузка, проверка размера и
  SHA-256; выключено — баннер «Доступно обновление лаунчера vX» + кнопка «Обновить лаунчер». Ошибка проверки/загрузки
  не фатальна: предупреждение в баннере + «Повторить», в лог — `SelfUpdate: ... failed`.
- **Применение**: `.new` в папке exe → `File.Move(exe, ExoWorldLauncher.old.exe)` → `File.Move(.new, exe)` (откат
  `old → exe` при ошибке) → запуск нового exe с `--updated` (повторная проверка обновления в нём пропускается) → выход
  текущего процесса. Если папка недоступна для записи — fallback: копия в `%LOCALAPPDATA%\Programs\ExoWorld Launcher`
  и запуск оттуда. `*.old.exe` / `*.new` / старые временные загрузки удаляются при следующем запуске (в т.ч. при
  `--version`). В GUI перезапуск откладывается, пока идёт загрузка/установка игры (баннер «…готово» + «Перезапустить»).
- **Тестовый CLI**: `--self-update <log>` — тот же код `LauncherUpdater` (fetch → download → verify → apply →
  restart), логи `UPDATE_NONE / UPDATE_REMOTE / UPDATE_PROGRESS / UPDATE_VERIFIED / UPDATE_APPLIED / UPDATE_FAILED`.

## 4. Release-скрипты

- `make_release.ps1`: параметр `-InstallerExe` (по умолчанию `Launcher\ExoWorldLauncherSetup.exe`); в манифест
  добавлены поля выше; оба exe копируются в `Release\v<версия>\`. Если установщика нет — предупреждение, ассет и поля
  `installer*` опускаются. Скрипт сделан pure ASCII.
- `publish_release.ps1`: загружает `latest.json` → `ExoWorldLauncher.exe` → `ExoWorldLauncherSetup.exe` →
  `ExoWorld-PC-*.zip.NNN`; логика draft → upload → publish не менялась. Pure ASCII.

## 5. Результаты тестов

Все тесты — на изолированных данных; реальные `%APPDATA%`, рабочий стол, меню «Пуск» и ключ удаления HKCU не
затрагивались (проверено: `HKCU\...\Uninstall\ExoWorldLauncher` отсутствует, ярлыков на реальном рабочем столе нет,
`HKCU\Software\ExoWorldSetupTest` удалён).

| Тест | Результат |
|---|---|
| `python Scripts\release\test_launcher_update.py` | **39/39 PASS**: сборка фейкового лаунчера 0.10.4 (`-Define TEST_FAKE_VERSION`); CLI happy path (0.10.3 → загрузка → SHA-256 → замена → перезапуск 0.10.4 → очистка `.old.exe`); неверный SHA-256 (код 2, exe остаётся 0.10.3); неверный размер (код 2); та же версия (`UPDATE_NONE`); старый манифест без полей лаунчера (`UPDATE_NONE`); 404 (`UPDATE_FAILED fetch`, exe не тронут); GUI-автообновление при запуске (окно 0.10.3 само заменилось на 0.10.4 и перезапустилось, в `launcher.log` — verified + applied); GUI с `autoUpdateLauncher=0` (только баннер, без скачивания); `make_release.ps1` на тестовом stage (старые поля + новые поля + оба exe + 3 части); `--selftest-update` против локального релиза (`SELFTEST_OK`, файлы/версия/паки на месте, `*.pdb` исключены); `--check-only` (`CHECK_OK`). |
| `python Scripts\release\test_installer.py` | **60/60 PASS** (на сборке установщика `38f9486f…`; в финальной сборке `55b4104e…` после этого прогона изменена только косметика — футер и кнопки подняты на 8 px, логика не менялась; UI-прогон не повторялся, т.к. в это время был запущен `ExoWorld.exe`): silent install (exit 0, SHA-256 лаунчера, `Uninstall.exe` = копия установщика, нет `.tmp`); значения реестра; ярлыки рабочего стола и меню «Пуск» (чтение через `WScript.Shell`: TargetPath, WorkingDirectory, IconLocation, Description); silent upgrade; `/nodesktop /nostartmenu`; `/uninstall` из внешнего setup exe (папка удалена сразу); `Uninstall.exe /uninstall /S` (самоудаление папки, реестр и ярлыки удалены); чужие ярлыки остаются; ошибка `/DIR=C:\` (код 1); закрытие запущенного лаунчера при upgrade и uninstall; UI-поток (реальные клики `BM_CLICK`: «Установить» → файлы/реестр/ярлыки → «Готово» → exit 0; `Uninstall.exe /uninstall` → подтверждение → «Удалить» → «Готово» → папка самоудалилась). |
| `python Scripts\release\test_launcher_ui.py` | **6/6 PASS**: скриншоты состояний fresh / latest / update / en / banner (манифест с лаунчером 0.10.4 и выключенным автообновлением) / offline (404); в `launcher.log` нет исключений. |
| Сборка `Launcher\build_launcher.ps1` | `LAUNCHER_BUILD_OK` (239 616 байт), `SETUP_BUILD_OK` (577 024 байт), без предупреждений csc. |

Скриншоты: `Docs/Screenshots/stage58_launcher_update.png` (основное состояние), `stage58_launcher_fresh.png`,
`stage58_launcher_banner.png`, `stage58_launcher_en.png`, `stage58_launcher_latest.png`, `stage58_setup_install.png`,
`stage58_setup_done.png`, `stage58_setup_uninstall_confirm.png`, `stage58_setup_uninstalled.png`.

## 6. Что важно знать интегратору

- Сборка перед релизом: `Launcher\build_launcher.ps1` (обязательно пересобрать, если менялся лаунчер — установщик
  встраивает актуальный `ExoWorldLauncher.exe` и его SHA-256). Затем `make_release.ps1 -Version 0.10.3` (или новее)
  и `publish_release.ps1` — новых ассетов один: **`ExoWorldLauncherSetup.exe`** (после `ExoWorldLauncher.exe`, до частей).
- `latest.json` стал больше (~+600 байт), поля `launcher*`/`installer*` обязательны для самообновления; без
  `launcherVersion` старые лаунчеры и новый просто пропускают самообновление.
- Для будущего релиза лаунчера: поднять `LauncherInfo.Version` + `AssemblyFileVersion` в `ExoWorldLauncher.cs`
  (и `SetupInfo.Version` + `AssemblyFileVersion` в `ExoWorldLauncherSetup.cs`), пересобрать, выпустить релиз —
  лаунчеры игроков (0.10.3+) обновятся сами при следующем запуске. Версия игры (`version` в манифесте) и версия
  лаунчера независимы.
- Реальный `publish_release.ps1` (с токеном GitHub) и `make_release.ps1` на полном ~5 ГБ пакете не запускались.

## 7. Не проверено вживую / ограничения

- Реальный self-update на боевом GitHub-релизе (использован локальный HTTP-сервер и фейковый exe 0.10.4; путь
  `releases/latest/download/ExoWorldLauncher.exe` логически идентичен).
- Fallback самообновления при недоступной для записи папке exe (например, `Program Files`) — код есть, отдельным
  тестом с правами только чтения не проверялся (нужен другой пользователь/ACL).
- Ветка GUI «обновление готово, но идёт загрузка игры → отложенный перезапуск» — код есть, автотестом не покрыта
  (CLI/GUI тесты покрывают немедленный перезапуск и режим «только баннер»).
- Самообновление при закрытом окне во время скачивания (фоновый поток завершается вместе с процессом, временный файл
  в `%TEMP%` подчищается при следующем запуске через 12 ч) — приемлемо, не тестировалось.
- Масштабирование 125–200% DPI: раскладка и шрифты масштабируются через `Ui.Scale`; на тестовой машине DPI = 100%
  (проверено только логикой масштабирования, не визуально на HiDPI-мониторе).
- Тёмный скроллбар «Что нового»: на Win11 применяется `DarkMode_Explorer`; на старых сборках Win10 останется
  системный светлый скроллбар.
- Установка/обновление игры на реальном большом релизе (3+ ГБ, докачка Range) не перепроверялись — код `UpdateService`
  сохранён без изменений логики; регрессия проверена на локальном мини-релизе (`--selftest-update`, `--check-only`).
- `README.md` в корне репозитория и прочие документы не обновлялись (вне области задачи).
