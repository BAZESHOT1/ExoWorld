# ExoWorld Launcher — установщик игры, автообновление и запуск (v0.10.3)

`Launcher/` содержит два самодостаточных WinForms-приложения (.NET Framework 4.8, один exe каждое, собираются встроенным
`csc.exe`, без внешних зависимостей):

| Файл | Назначение | Размер |
|---|---|---|
| `ExoWorldLauncher.exe` | лаунчер: установка/обновление игры, самообновление, запуск `ExoWorld.exe` | ~234 КБ |
| `ExoWorldLauncherSetup.exe` | per-user установщик/деинсталлятор лаунчера (внутри — `ExoWorldLauncher.exe` + иконка) | ~563 КБ |

Исходники: `ExoWorldLauncher.cs`, `ExoWorldLauncherSetup.cs`, `IconGen.cs` (генератор иконки), `app.manifest`
(asInvoker + DPI aware + Common Controls 6). Иконка: `ExoWorldLauncher.ico` (16…256 px, генерируется `make_icon.ps1`).

## Лаунчер: что умеет

1. **Проверка релиза.** При открытии читает `latest.json` последнего релиза GitHub:
   `https://github.com/BAZESHOT1/ExoWorld/releases/latest/download/latest.json` (без GitHub API). Сравнивает версию
   с установленной (`<папка установки>\ExoWorld.version`).
2. **Состояния и кнопки:** проверка обновлений → «Установить игру · vX» (не установлена) → «Обновить до vX» (есть
   новая версия) → «Играть · vX» (актуально). Дополнительно: «Играть» (при наличии обновления), «Проверить обновления»,
   «Отмена» (во время загрузки), «Обзор…» (выбор папки установки; по умолчанию `%LOCALAPPDATA%\ExoWorld`, путь
   сохраняется). В карточке статуса — цветной индикатор состояния, плитки «Установлено» / «На GitHub», сообщение,
   прогресс-бар с процентом, МБ / МБ, скоростью (МБ/с) и оставшимся временем.
3. **Установка/обновление игры** (в фоне, UI не блокируется):
   - проверка свободного места на диске (архив + 3.2 ГБ + запас; в карточке папки показывается свободно/требуется);
   - загрузка частей `ExoWorld-PC-<версия>.zip.001…` (докачка через HTTP Range, кэш уже скачанных частей в
     `%TEMP%\ExoWorldSetup-<версия>-<pid>`);
   - проверка размера и SHA-256 каждой части, склейка архива, проверка размера и SHA-256 архива;
   - распаковка в `<папка>.staging` (защита от path traversal), проверка наличия `ExoWorld.exe`;
   - замена установки (удаляются только `ExoWorld\`, `Engine\`, `ExoWorld.exe`, `Play_ExoWorld.bat`, `ExoWorld.version`,
     `NOTICES.txt`, `Manifest_*.txt`; при ошибке до этого шага старая версия не тронута);
   - запись `ExoWorld.version` и `Play_ExoWorld.bat`; очистка временных файлов; при включённом чекбоксе «Запустить игру
     после установки» — запуск `ExoWorld.exe` (без принудительных `-windowed`/`-ResX`, игра сама решает по сохранённым
     настройкам).
4. **Оформление.** Тёмное стекло + оранжевый акцент ExoWorld: безрамочное окно со скруглёнными углами, перетаскивание
   за шапку, изменение размера за края (мин. 900×712 в логических px), векторная графика (планета с кольцом, звёзды,
   логотип, иконки кнопок рисуются через GDI+), плавное появление окна, анимация hover/pressed кнопок, «дышащий»
   индикатор и шиммер на прогресс-баре. Высокое DPI: `SetProcessDPIAware()` + масштабирование `Ui.Scale` (шрифты и
   раскладка масштабируются от системного DPI). Запоминаются позиция и размер окна.
5. **RU / EN.** Переключатель `RU | EN` в шапке; выбор сохраняется. По умолчанию — русский, для не-русской локали
   Windows — английский. Сообщения об ошибках загрузки/распаковки в `UpdateService` двуязычные.
6. **«Что нового».** Правая панель читает `notes` (или `releaseNotes`) из `latest.json`; если пусто — показывает
   описание возможностей. Текст можно выделять и копировать, прокрутка колесом/скроллбаром (тёмный на Win10 1809+/Win11).
7. **Прочее.** Ссылки «Релизы GitHub ↗» и «README ↗» (открываются в браузере), чекбоксы «Запустить игру после
   установки» и «Автообновление лаунчера», футер с версией лаунчера, `Esc` — отмена загрузки или закрытие окна, при
   закрытии во время установки — подтверждение. Лог: `%APPDATA%\ExoWorldLauncher\launcher.log`.

### Настройки

`%APPDATA%\ExoWorldLauncher\config.txt` (key=value; старый формат с одной строкой `installDir=…` читается):

```text
installDir=C:\Users\<user>\AppData\Local\ExoWorld
lang=ru                      # ru | en | пусто = по локали Windows
autoUpdateLauncher=1         # 1 = автоскачивание и автоустановка обновлений лаунчера, 0 = только баннер с кнопкой
windowX=… windowY=… windowW=… windowH=…
```

Каталог данных можно перенаправить для тестов: env `EXO_LAUNCHER_DATA_DIR` или `--data-dir <dir>`.

## Самообновление лаунчера (проверка при запуске)

1. При запуске (параллельно с проверкой игры, в фоне) лаунчер читает тот же `latest.json` и смотрит поля
   `launcherVersion`, `launcherSha256`, `launcherSize` (опционально `launcherUrl`). Старый манифест без
   `launcherVersion` — молча пропускается. Сравнение версий — числовое (`UpdateService.CompareVersions`).
2. Если `launcherVersion` новее версии запущенного exe (`LauncherInfo.Version`), показывается баннер под шапкой:
   - «Автообновление лаунчера» включено (по умолчанию) — файл `ExoWorldLauncher.exe` (URL = каталог `latest.json` +
     `ExoWorldLauncher.exe`) скачивается в фоне во временный файл, баннер показывает %/МБ/скорость;
   - выключено — баннер «Доступно обновление лаунчера vX» и кнопка «Обновить лаунчер».
3. После загрузки проверяются **размер** (`launcherSize`, если > 0) и **SHA-256** (`launcherSha256`, обязателен; без
   корректного хеша обновление не применяется). Ошибка/несовпадение — не фатально: лаунчер продолжает работать,
   в баннере предупреждение и кнопка «Повторить», в лог пишется `SelfUpdate: ... failed`.
4. Применение (потокобезопасно, без «полуобновлённого» состояния):
   - проверенный файл копируется в `<папка exe>\ExoWorldLauncher.exe.new`;
   - запущенный exe переименовывается в `ExoWorldLauncher.old.exe` (переименование работающего exe на NTFS разрешено),
     затем `.new` переименовывается в `ExoWorldLauncher.exe`; при ошибке второго шага выполняется откат
     (`old → ExoWorldLauncher.exe`);
   - запускается новый экземпляр с аргументом `--updated` (повторная проверка самообновления в нём пропускается —
     защита от циклов; если версия в манифесте равна текущей, обновление не запускается), текущий процесс выходит.
   - Если в GUI в этот момент идёт загрузка/установка игры, баннер ждёт окончания («Обновление лаунчера vX готово»,
     кнопка «Перезапустить»), и перезапуск происходит после завершения операции.
   - Если папка exe недоступна для записи (например, `Program Files`), fallback: новый exe копируется в
     `%LOCALAPPDATA%\Programs\ExoWorld Launcher\ExoWorldLauncher.exe` и запускается оттуда (в логе — `fallback`).
   - Остатки (`*.old.exe`, `*.exe.new`, старые `%TEMP%\ExoWorldLauncher-*.exe` старше 12 ч) удаляются при следующем
     запуске (best-effort; `.old.exe` удалится, как только завершится предыдущий процесс).
5. CLI-режим для тестов/автоматизации: `ExoWorldLauncher.exe --self-update <log>` — тот же код (`LauncherUpdater`),
   пишет в лог `UPDATE_REMOTE / UPDATE_PROGRESS / UPDATE_VERIFIED / UPDATE_APPLIED` либо `UPDATE_NONE` (нет обновления
   или старый манифест) / `UPDATE_FAILED <этап>: <причина>`; коды возврата 0 (обновлено/не требуется), 2 (ошибка
   загрузки/проверки), 3 (ошибка применения), 4 (прочее).

## Установщик лаунчера `ExoWorldLauncherSetup.exe`

Собственный per-user установщик (без прав администратора, без внешних инструментов вроде Inno Setup). Внутри exe —
ресурсы `ExoWorldLauncher.Embedded.exe` (лаунчер) и `ExoWorldLauncher.Embedded.ico`, а также сгенерированные при сборке
константы `EmbeddedInfo.LauncherSize` / `EmbeddedInfo.LauncherSha256`; перед установкой встроенный лаунчер проверяется
по размеру и SHA-256 (при повреждении — ошибка, установка не выполняется).

**UI** (тёмное стекло + оранжевый, 680×460, безрамочное со скруглением, RU/EN по локали):
- страница установки: путь установки (по умолчанию `%LOCALAPPDATA%\Programs\ExoWorld Launcher`, кнопка «Обзор…»),
  чекбоксы «Создать ярлык на рабочем столе» (вкл.), «Создать ярлык в меню «Пуск»» (вкл.), «Запустить ExoWorld Launcher
  после установки» (вкл.), свободное место на диске; кнопки «Установить» / «Отмена»;
- прогресс с этапами и прогресс-баром; страница «Готово» (список действий, чекбокс запуска, «Готово» / «Открыть
  папку»); страница ошибки (текст, путь к журналу `%TEMP%\exoworld_launcher_setup.log`, «Повторить» / «Закрыть»);
- режим удаления (`/uninstall`): подтверждение «Удалить ExoWorld Launcher?» → прогресс → «ExoWorld Launcher удалён».

**Что делает установка:**
1. Проверяет встроенный лаунчер (размер + SHA-256) и свободное место (≥ 16 МБ).
2. Если лаунчер запущен **из папки установки** (`MainModule.FileName` совпадает с `<dir>\ExoWorldLauncher.exe`): в UI —
   вопрос «Закрыть его и продолжить?» (затем `CloseMainWindow`, при необходимости Kill); в тихом режиме — вежливое
   закрытие (`CloseMainWindow`, ожидание 5 с), если не закрылся — ошибка с кодом 1 (без принудительного убийства).
   Лаунчеры из других папок не трогаются.
3. Создаёт папку, атомарно заменяет `ExoWorldLauncher.exe` (`.tmp` → `File.Replace`/переименование).
4. Копирует себя как `Uninstall.exe` в папку установки.
5. Ярлыки через COM `WScript.Shell` (`CreateShortcut`): `ExoWorld Launcher.lnk` на рабочем столе
   (`DesktopDirectory`) и в `%APPDATA%\Microsoft\Windows\Start Menu\Programs`; TargetPath = установленный exe,
   WorkingDirectory = папка установки, IconLocation = `<exe>,0`, Description заполняется. Повторная установка
   (upgrade) перезаписывает файлы, ярлыки и запись реестра.
6. Реестр (per-user, `HKCU`, раздел `Software\Microsoft\Windows\CurrentVersion\Uninstall\ExoWorldLauncher`):
   `DisplayName="ExoWorld Launcher"`, `DisplayVersion="0.10.3"`, `Publisher="ExoWorld Project"`,
   `InstallLocation=<dir>`, `DisplayIcon="<dir>\ExoWorldLauncher.exe,0"`,
   `UninstallString="<dir>\Uninstall.exe" /uninstall`, `QuietUninstallString="<dir>\Uninstall.exe" /uninstall /S`,
   `EstimatedSize` (DWORD, КБ), `NoModify=1`, `NoRepair=1`, `InstallDate=yyyyMMdd`, `URLInfoAbout`, `Comments`.
   Запись видна в «Параметры → Приложения → Установленные приложения» (Windows 10/11) / «Программы и компоненты».

**Удаление** (`Uninstall.exe /uninstall` или `ExoWorldLauncherSetup.exe /uninstall`):
- закрывает запущенный лаунчер из папки установки (см. выше);
- удаляет **только свои** ярлыки: `ExoWorld Launcher.lnk` на рабочем столе и в меню «Пуск» удаляется, только если его
  TargetPath указывает внутрь папки установки (или не читается); чужие ярлыки с таким же именем не трогаются;
- удаляет ключ реестра `HKCU\...\Uninstall\ExoWorldLauncher`;
- удаляет файлы: если запущен `Uninstall.exe` из папки установки — удаляет всё, кроме себя, и планирует
  самоудаление через `cmd /c ping -n 3 127.0.0.1 >nul & rd /s /q "<dir>"` (с повтором); если установщик запущен из
  другой папки (`ExoWorldLauncherSetup.exe /uninstall`) — удаляет папку сразу. Установленная игра ExoWorld не
  затрагивается.

### Командная строка установщика (silent / автоматизация)

```text
ExoWorldLauncherSetup.exe [/S | /silent] [/DIR=<path> | /D=<path>] [/nodesktop] [/nostartmenu] [/nolaunch] [/launch]
ExoWorldLauncherSetup.exe /uninstall [/S | /silent] [/DIR=<path>]
ExoWorldLauncherSetup.exe /help
```

| Флаг | Действие |
|---|---|
| `/S`, `/silent` | без UI и вопросов; результат в stdout/`%TEMP%\exoworld_launcher_setup.log` (`INSTALL_OK`, `SILENT_RESULT OK/FAILED`) |
| `/DIR=<path>`, `/D=<path>` | папка установки (по умолчанию `%LOCALAPPDATA%\Programs\ExoWorld Launcher`; для `/uninstall` — какую папку удалять, иначе берётся `InstallLocation` из реестра) |
| `/nodesktop` | не создавать ярлык на рабочем столе |
| `/nostartmenu` | не создавать ярлык в меню «Пуск» |
| `/nolaunch` | в UI — снять галку «Запустить ExoWorld Launcher после установки»; в тихом режиме лаунчер и так не запускается |
| `/launch` | (тихий режим) запустить установленный лаунчер после установки |
| `/uninstall` | режим удаления (в UI — с подтверждением, с `/S` — без) |
| `/forceclose` | разрешить принудительно закрыть запущенный лаунчер из папки установки (тихий режим) |
| `/desktop=<dir>`, `/startmenu=<dir>`, `/regkey=<subkey>` | **тестовые переопределения**: каталоги ярлыков и подраздел `HKCU\<subkey>` (по умолчанию `Software\Microsoft\Windows\CurrentVersion\Uninstall\ExoWorldLauncher`). При удалении с переопределениями их нужно передать повторно. |

Коды возврата: `0` — успех, `1` — ошибка (или отмена в silent-режиме невозможна — вопросы не задаются).

## Командная строка лаунчера (QA / автоматизация)

```text
ExoWorldLauncher.exe [--install-dir <dir>] [--data-dir <dir>] [--manifest=<url>] [--lang ru|en] [--updated]
ExoWorldLauncher.exe --version                 # печатает 0.10.3 в stdout (работает при перенаправленном stdout)
ExoWorldLauncher.exe --version-out <file>      # пишет версию в файл (не требует консоли) и выходит
ExoWorldLauncher.exe --check-only <outFile>    # читает latest.json, пишет CHECK_OK version=… / SELFTEST_FAIL …
ExoWorldLauncher.exe --selftest-update <dir> <outLogFile>   # полная установка игры без окна (SELFTEST_OK …)
ExoWorldLauncher.exe --self-update <outLogFile>             # самообновление без окна (UPDATE_APPLIED / UPDATE_NONE / UPDATE_FAILED)
```

Переменные окружения (тесты/зеркала): `EXO_LAUNCHER_MANIFEST_URL` (URL `latest.json`; части архива, `ExoWorldLauncher.exe`
и `ExoWorldLauncherSetup.exe` берутся из того же каталога), `EXO_LAUNCHER_DATA_DIR` (каталог config/log вместо
`%APPDATA%\ExoWorldLauncher`), `EXO_LAUNCHER_RESTART_ARGS` (доп. аргументы перезапуска после самообновления,
например `--version-out=<file>`).

## Сборка

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Launcher\build_launcher.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File Launcher\build_launcher.ps1 -LauncherOnly   # только лаунчер
powershell -NoProfile -ExecutionPolicy Bypass -File Launcher\build_launcher.ps1 -Out <path> -Define TEST_FAKE_VERSION -LauncherOnly
```

- `build_launcher.ps1` (чистый ASCII) компилирует `ExoWorldLauncher.cs` через
  `C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe` (`/target:winexe /optimize+ /utf8output /codepage:65001`,
  ссылки `System`, `System.Core`, `System.Drawing`, `System.Windows.Forms`, `System.Net.Http`, `System.IO.Compression`,
  `System.IO.Compression.FileSystem`, `/win32manifest:app.manifest`, `/win32icon:ExoWorldLauncher.ico`), печатает размер и
  SHA-256. Если иконки нет — вызывает `make_icon.ps1`.
- Затем генерирует во временной папке `EmbeddedInfo.g.cs` (размер и SHA-256 только что собранного лаунчера),
  компилирует `ExoWorldLauncherSetup.cs` с `/resource:ExoWorldLauncher.exe,ExoWorldLauncher.Embedded.exe` и
  `/resource:ExoWorldLauncher.ico,ExoWorldLauncher.Embedded.ico`, печатает `SETUP_BUILD_OK` и SHA-256.
- Определение версии: `LauncherInfo.Version` в `ExoWorldLauncher.cs` и `AssemblyFileVersion` (0.10.3) в обоих exe;
  `SetupInfo.Version` в `ExoWorldLauncherSetup.cs` и его `AssemblyFileVersion`. `-Define TEST_FAKE_VERSION` собирает
  тестовый лаунчер 0.10.4 (для проверки самообновления).
- Временные файлы сборки — только в `%TEMP%`, в репозитории остаются исходники + `ExoWorldLauncher.ico` +
  `ExoWorldLauncher.exe` + `ExoWorldLauncherSetup.exe`.

## Подготовка и публикация релиза

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Launcher\build_launcher.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\package.ps1 -Config Development
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\release\make_release.ps1 -Version 0.10.3
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\release\publish_release.ps1 -Version 0.10.3
```

- `make_release.ps1` (ASCII) параметры: `-Version`, `-StageDir`, `-OutDir`, `-PartSizeBytes`, `-Notes`, `-LauncherExe`
  (по умолчанию `Launcher\ExoWorldLauncher.exe`), `-InstallerExe` (по умолчанию `Launcher\ExoWorldLauncherSetup.exe`).
  Кладёт в `Release\v<версия>\` части архива, `latest.json`, `ExoWorldLauncher.exe`, `ExoWorldLauncherSetup.exe`.
  Если `InstallerExe` отсутствует — предупреждение, ассет и поля `installer*` пропускаются (лаунчер и игра работают).
- `latest.json` (схема 1; существующие поля не менялись по смыслу):

| Поле | Описание |
|---|---|
| `schema`, `version`, `tag`, `exe`, `archive{name,size,sha256}`, `parts[{name,size,sha256}]`, `installBytes` | как раньше (игра) |
| `notes` | текст из `-Notes` (как раньше) |
| `releaseNotes` | дубль `notes` (лаунчер читает `notes`, при пустом — `releaseNotes`) |
| `launcherVersion`, `launcherSha256`, `launcherSize` | версия (из `FileVersion` exe), SHA-256 и размер `ExoWorldLauncher.exe` — для самообновления |
| `installerVersion`, `installerSha256`, `installerSize` | то же для `ExoWorldLauncherSetup.exe` |
| `published` | UTC-время сборки манифеста (как раньше) |

- `publish_release.ps1` (ASCII) загружает ассеты в порядке: `latest.json` → `ExoWorldLauncher.exe` →
  `ExoWorldLauncherSetup.exe` → `ExoWorld-PC-*.zip.NNN`, держит релиз черновиком и публикует в конце (как раньше).

## Тесты

```powershell
python Scripts\release\test_launcher_update.py   # самообновление (CLI + GUI) + make_release + установка игры (--selftest-update)
python Scripts\release\test_installer.py         # установщик: silent install/upgrade/uninstall, реестр, ярлыки, UI-клики; --no-ui
python Scripts\release\test_launcher_ui.py       # скриншоты состояний лаунчера (fresh/latest/update/en/banner/offline)
```

Все три работают в изолированных песочницах (`%TEMP%\exo_update_test`, `%TEMP%\exo_install_test`, `Saved\QA\launcher_test`)
и с переопределёнными `EXO_LAUNCHER_DATA_DIR` / `/desktop=` / `/startmenu=` / `/regkey=`, не затрагивая реальные
`%APPDATA%`, рабочий стол, меню «Пуск» и ключ удаления. Скриншоты: `Saved\QA\...`, избранные — `Docs\Screenshots\stage58_*.png`.

## Ограничения

- Оба exe не подписаны сертификатом (SmartScreen покажет предупреждение о неизвестном издателе).
- Самообновление использует `launcherSha256` из `latest.json`, который отдаётся с GitHub по HTTPS; отдельной подписи
  манифеста нет. При несовпадении хеша/размера обновление отклоняется.
- Если запущенный лаунчер находится в папке только для чтения, обновление ставится в
  `%LOCALAPPDATA%\Programs\ExoWorld Launcher` (fallback), а не рядом с исходным exe.
- Ошибки установки игры приходят из `UpdateService` (двуязычные для основных проверок); язык интерфейса — RU/EN,
  подсказка в диалоге выбора папки — системная.
- Докачка поддерживается на уровне части (`Range`); если сервер не поддерживает Range, часть качается заново.
- Во время замены файлов запущенная игра может блокировать `ExoWorld.exe` — лаунчер попросит закрыть игру и повторить.
- `publish_release.ps1` с реальным GitHub-токеном и `make_release.ps1` на полном пакете игры в этом этапе не
  запускались (проверены на маленьком тестовом stage).
