# ExoWorld Launcher — установщик, автообновление и запуск игры

`ExoWorldLauncher.exe` — небольшое WinForms-приложение (.NET Framework 4.x, встроен в Windows 10/11; один файл ~47 КБ,
собирается встроенным `csc.exe` без внешних зависимостей). Он:

1. При открытии читает манифест последнего релиза GitHub:
   `https://github.com/BAZESHOT1/ExoWorld/releases/latest/download/latest.json` (без GitHub API и его лимитов).
2. Сравнивает версию из манифеста с установленной (`<папка установки>\ExoWorld.version`).
3. Показывает кнопку:
   - **«Установить игру · vX»** — если игра ещё не установлена (папка по умолчанию `%LOCALAPPDATA%\ExoWorld`,
     можно выбрать любую кнопкой «Выбрать папку…»; выбор сохраняется в `%APPDATA%\ExoWorldLauncher\config.txt`);
   - **«Обновить до vX»** — если на GitHub есть более новая версия релиза;
   - **«Играть · vX»** — если установлена последняя версия (кнопка «Играть» также доступна рядом при наличии обновления).
4. Установка/обновление (в фоне, с прогрессом и кнопкой «Отмена»):
   - проверка свободного места на диске (~архив + 3.2 ГБ + запас);
   - загрузка частей архива `ExoWorld-PC-<версия>.zip.001…` из релиза (докачка части через HTTP Range, если загрузка
     прервалась; уже скачанные и совпавшие по SHA-256 части берутся из кэша `%TEMP%\ExoWorldSetup-<версия>`);
   - проверка размера и SHA-256 каждой части, склейка в архив, проверка размера и SHA-256 всего архива;
   - распаковка в `<папка установки>.staging` (с защитой от path traversal), проверка наличия `ExoWorld.exe`;
   - замена установки: удаляются только старые `ExoWorld\`, `Engine\`, `ExoWorld.exe`, `Play_ExoWorld.bat`,
     `ExoWorld.version`, `NOTICES.txt`, `Manifest_*.txt`, затем файлы из staging переносятся на их место;
     при любой ошибке до этого шага старая версия остаётся нетронутой;
   - запись `ExoWorld.version` и `Play_ExoWorld.bat`; очистка временных файлов;
   - если включён чекбокс «Запустить игру после установки» (по умолчанию включён) — запуск
     `ExoWorld.exe -windowed -ResX=1600 -ResY=900 -WinX=40 -WinY=40`.
5. Если релиз на GitHub ещё не опубликован (404 на `latest.json`) или нет сети — лаунчер показывает понятное сообщение и
   сам повторяет проверку каждые 5 секунд (до 10 минут); кнопка «Повторить проверку» / «Проверить обновления» запускает
   проверку вручную. `publish_release.ps1` держит релиз черновиком, пока все ассеты не загружены (`latest.json` — первым),
   и публикует его только в конце, поэтому «полузагруженный» релиз не виден игрокам.
6. Язык интерфейса: русский, для не-русской локали Windows — английский. Стиль — тёмное стекло ExoWorld с оранжевым
   акцентом, перетаскивание окна за шапку, кнопки «—» / «✕». Логи: `%APPDATA%\ExoWorldLauncher\launcher.log`.

## Сборка

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Launcher\build_launcher.ps1
```

Использует `C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe` (C# 5) и ссылки `System.Windows.Forms`,
`System.Drawing`, `System.Net.Http`, `System.IO.Compression`, `System.IO.Compression.FileSystem`. Исходник —
`Launcher/ExoWorldLauncher.cs`.

## Командная строка (QA / автоматизация)

```text
ExoWorldLauncher.exe [--install-dir <папка>]
ExoWorldLauncher.exe --check-only <файл-результата>
ExoWorldLauncher.exe --selftest-update <папка установки> <лог-файл>
```

- `--check-only` — запрашивает `latest.json`, печатает версию/части в лог-файл (`CHECK_OK version=…`), код возврата 0.
- `--selftest-update` — полностью автоматическая установка без окна (тот же код `UpdateService.Install`): скачивание,
  проверка SHA-256, распаковка, замена, проверка `ExoWorld.exe`, `ExoWorld.version` и `ExoWorld-Windows.ucas`;
  последняя строка `SELFTEST_OK version=…` или `SELFTEST_FAIL …`; коды возврата 0 / 2–4.
- `--install-dir <папка>` — переопределить папку установки для GUI-запуска.

## Подготовка и публикация релиза

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\package.ps1 -Config Development
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\release\make_release.ps1 -Version 0.10.0
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\release\publish_release.ps1 -Version 0.10.0
```

- `make_release.ps1` копирует `Packaging\Development\Windows` без `*.pdb` во временную папку, упаковывает в
  `Release\v<версия>\ExoWorld-PC-<версия>.zip` (Deflate Optimal), режет архив на части по 1.5 ГБ
  (`≤ 2 ГиБ` — лимит GitHub на один файл релиза), считает SHA-256 частей и архива, пишет `latest.json` и кладёт рядом
  `ExoWorldLauncher.exe`.
- `publish_release.ps1` берёт токен из Git Credential Manager (`git credential fill`, ничего не хранится в репозитории),
  создаёт/обновляет GitHub Release `v<версия>` и загружает `latest.json`, `ExoWorldLauncher.exe` и части архива.
  Текст релиза — `Release\v<версия>\release_body.md` (если файл есть) или краткий текст по умолчанию.
- Для следующего релиза достаточно поднять версию (`Config/DefaultGame.ini: ProjectVersion`, `SExoMainMenu.cpp`),
  пересобрать пакет, выполнить `make_release.ps1 -Version X.Y.Z` и `publish_release.ps1 -Version X.Y.Z` — лаунчер у
  игроков сам увидит новый `latest.json` и предложит «Обновить до vX.Y.Z».

## Ограничения

- Лаунчер не подписан сертификатом (SmartScreen покажет предупреждение о неизвестном издателе).
- Самообновления лаунчера нет: новая версия лаунчера выкладывается ассетом `ExoWorldLauncher.exe` в релизе (файл
  совместим по формату `latest.json`, поле `schema = 1`).
- Докачка поддерживается на уровне части (`Range`); если сервер не поддерживает Range, часть скачивается заново.
- Во время замены файлов запущенная игра может блокировать `ExoWorld.exe` — лаунчер попросит закрыть игру и повторить.
- GitHub Release: один файл актива ≤ 2 ГиБ; при росте игры число частей увеличится автоматически (`make_release.ps1`).
