# Scripts/far — Stage 5.5 far terrain assets, QA and docs (Agent FARTERRAIN)

| File | Purpose |
|---|---|
| `build_far_assets.py` | UE 5.9 editor-Python pipeline: builds `/Game/Far/M_FarTerrain` (opaque Default Lit vertex-colour material: `VertexColor.RGB -> BaseColor`, `VertexColor.A -> far-water gloss`, world-space sine detail, distance haze). Idempotent; writes `SourceArt/Far/build_report.json`. |
| `run_far_assets.ps1` | Wrapper: waits until no `UnrealEditor*` process has been running for a few seconds (asset locks / other agents), then runs `Scripts/vegetation/run_ue_python.ps1` on `build_far_assets.py`. |
| `qa_far_terrain.ps1` | Windowed 1920x1080 Medium QA runner (`-game`, `SkipMenu=1`, `-ExoPerfLog`). Passes `-ExoFarQA=<OutDir> -ExoFarQAMode=<full|spawn|water>` so `UExoFarTerrainSubsystem` runs a built-in, focus-independent QA sequence (aim + `FScreenshotRequest` shots, cvar A/B, `ExoFarHighPoint` + `ExoTeleport`, `ExoPerf` windows with far on/off, 8 s simulated sprint) and logs `ExoFarQA:` / `ExoFarTerrain:` lines. Waits for the final `(done)` line and stops the game. |

## Typical commands

```powershell
# rebuild the material asset (only needed when build_far_assets.py changes)
powershell -ExecutionPolicy Bypass -File Scripts\far\run_far_assets.ps1

# build the game module (Scripts\build.ps1 refuses while any UnrealEditor* is running: "Live Coding is active").
# When other agents' game instances are open, call UBT directly with the hot-reload check disabled (compiles;
# the final link still needs the old UnrealEditor-ExoWorld.dll to be unloaded):
#   $env:UE_SDKS_ROOT = "D:\BuildTools"
#   & "D:\Epic Games\UE_5.9\Engine\Build\BatchFiles\Build.bat" ExoWorldEditor Win64 Development `
#       "-Project=$PWD\ExoWorld.uproject" -WaitMutex -FromMsBuild -NoHotReloadFromIDE
powershell -ExecutionPolicy Bypass -File Scripts\build.ps1 -Target Editor

# windowed QA (full sequence, waits up to N s for other agents' game instances to finish)
powershell -ExecutionPolicy Bypass -File Scripts\far\qa_far_terrain.ps1 -Mode full -WaitExclusiveSec 300
# screenshots + summary: Saved\QA\stage55\ ; log: Saved\Logs\qa55_far_full.log
```

QA modes (`-Mode`): `full` (high-vantage panorama, hero + A/B, view2, perf on/off/on, simulated sprint),
`spawn` (spawn panorama + perf on/off/on), `water` (optional far hydrology water, `Exo.FarTerrain.WaterRadius 120000`).
Optional `-HeroYaw <deg> -HeroPitch <deg>` override the hero view direction.

## Runtime console commands / cvars (implemented in `World/ExoFarTerrainSubsystem.cpp`)

Commands: `ExoFarInfo`, `ExoFarRebuild`, `ExoFarHighPoint [radiusM]`, `ExoFarShot <absPath.png> [yaw] [pitch] [settleSeconds]`.

Cvars: `Exo.FarTerrain` (0/1), `Exo.FarTerrain.Distance` (280000 cm), `Exo.FarTerrain.Lod0Radius` (45000),
`Exo.FarTerrain.Lod1Radius` (140000), `Exo.FarTerrain.RebuildCm` (1600), `Exo.FarTerrain.ZBias` (-45),
`Exo.FarTerrain.RimHeight` (9800), `Exo.FarTerrain.RimStart` (0.70), `Exo.FarTerrain.WaterRadius` (0 = off),
`Exo.FarTerrain.Workers` (2), `Exo.FarTerrain.Haze` (0.35), `Exo.FarTerrain.HazeStart` (120000),
`Exo.FarTerrain.HazeEnd` (320000), `Exo.FarTerrain.BuildInterval` (0.15), `Exo.FarTerrain.Log` (0).

See `STAGE_5_5_FARTERRAIN.md` (project root) for the design, measurements and QA observations.
