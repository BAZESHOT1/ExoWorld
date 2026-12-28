# STAGE 5 — источники ассетов (инженерное строительство и промышленность)

## 1. Собственные процедурные ассеты (CC0, в git)

Внешние модели/текстуры для Stage 5 не скачивались: все 25 моделей и 21 текстура сгенерированы нашими
скриптами (numpy/PIL → glTF 2.0 → импорт в UE 5.9 Python, Nanite включён для 13 мешей > 2k треугольников).

| Что | Скрипт | Исходники | Контент UE |
|---|---|---|---|
| 7 тайлящихся PBR-наборов: `T_WoodPlanks`, `T_WoodFrame`, `T_StoneBrick`, `T_MetalPanel`, `T_DeviceMetal`, `T_SolarCells`, `T_Rubber` × `_D/_N/_ORM` (21 PNG, 2048²/1024²) | `Scripts/construction/gen_construction_textures.py` | `SourceArt/Construction/Textures/` | `/Game/Construction/Textures/` |
| 25 моделей: 16 строительных (`SM_Con_{wood,stone}_{block,wall,floor,ceiling,corner,stairs,slope,frame}`), `SM_Con_pipe`, `SM_Con_container`, `SM_Con_battery_large`, `SM_Con_battery_small`, `SM_Con_solar_panel`, `SM_Con_refiner`, `SM_Con_assembler`, `SM_Tool_Mallet`, `SM_Tool_Pickaxe` | `Scripts/construction/gen_construction_assets.py` | `SourceArt/Construction/Generated/` | `/Game/Construction/Meshes/` |
| 8 мастер-материалов (`M_Con_Wood/Stone/Metal/Solar/Device/Rubber/GreyClay/FrameGhost`) + 15 MI | `Scripts/construction/import_construction_assets.py` | — | `/Game/Construction/Materials/` |

Импорт идемпотентен (`import_report.json`: 21 текстура, 8 мастеров, 15 MI, 25 мешей, 0 ошибок/предупреждений);
коллизия — боксы, для ступеней/склонов `CTF_UseComplexAsSimple`. Скрипты и README пайплайна —
`Scripts/construction/README.md`.

## 2. Сторонние паки

Stage 5 не добавляет новых сторонних паков. По-прежнему используются паки пользователя из Stage 2–4
(`Content/Light_Foliage`, `Content/BlackAlder`, `Content/MSPresets`, `Content/Frostscape`, `Content/FogArea`,
`Content/PebblesStonePack`) — они исключены из публичного git (`.gitignore`) и не перераспространяются.

## 3. Лицензии

- Процедурные модели/текстуры/материалы Stage 5 — оригинальные, CC0 1.0 (автор ExoWorld).
- Код проекта — BSD-3-Clause (`LICENSE`).
