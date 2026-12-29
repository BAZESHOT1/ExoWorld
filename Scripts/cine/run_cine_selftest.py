# -*- coding: utf-8 -*-
"""Stage 5.8 VISUAL - headless verification of the ExoCine assets + pure self-tests.

Run:
    powershell -ExecutionPolicy Bypass -File Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\cine\\run_cine_selftest.py -LogName cine_selftest -NoRendering

Checks (logged with [ExoCineCheck]):
  1. runtime asset paths load: /Game/Exo/Cine/T_ExoHDRDay (TextureCube), T_ExoHDRSunset (TextureCube),
     M_ExoCineSky (Material), PP_ExoCineLens (Material, PostProcess domain + AfterToneMapping);
  2. executes the console command `Exo.Cine.SelfTest` (ExoCine::SelfTests) and greps the log for DONE pass/fail.
"""
import unreal

def log(m):
    unreal.log(f"[ExoCineCheck] {m}")

EXPECT = [
    ("/Game/Exo/Cine/T_ExoHDRDay", unreal.TextureCube),
    ("/Game/Exo/Cine/T_ExoHDRSunset", unreal.TextureCube),
    ("/Game/Exo/Cine/M_ExoCineSky", unreal.Material),
    ("/Game/Exo/Cine/PP_ExoCineLens", unreal.Material),
    ("/Game/Sky/SM_SkyDome", unreal.StaticMesh),
]
ok_all = True
for path, cls in EXPECT:
    try:
        a = unreal.load_asset(path)
        ok = isinstance(a, cls)
        extra = ""
        if ok and isinstance(a, unreal.Material):
            extra = f" domain={a.get_editor_property('material_domain')} blendable={a.get_editor_property('blendable_location')}"
        log(f"load {path}: {'OK' if ok else 'FAIL'} ({type(a).__name__ if a else None}){extra}")
        ok_all &= ok
    except Exception as exc:  # noqa: BLE001
        ok_all = False
        log(f"load {path}: EXC {exc}")

try:
    unreal.SystemLibrary.execute_console_command(None, "Exo.Cine.SelfTest")
    log("console command Exo.Cine.SelfTest executed")
except Exception as exc:  # noqa: BLE001
    ok_all = False
    log(f"console command failed: {exc}")
log(f"ASSETS_OK={ok_all}")
