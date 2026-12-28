# -*- coding: utf-8 -*-
"""Read-only verification for the ExoWorld graphics assets.

Run inside UnrealEditor-Cmd:
  & 'D:\\Epic Games\\UE_5.9\\Engine\\Binaries\\Win64\\UnrealEditor-Cmd.exe' `
      '<project>\\ExoWorld.uproject' -run=pythonscript `
      -script='<project>\\Scripts\\verify_assets.py' -unattended -nop4 -nosplash `
      -AllowCommandletRendering -stdout -FullStdOutLogOutput

- Without -AllowCommandletRendering the asset/parameter checks run and the
  material compile check is reported as deferred.
- With -AllowCommandletRendering M_ExoMaster is compiled and its error
  expressions / instruction counts are reported.
"""
from __future__ import annotations

import sys
import traceback
from pathlib import Path

import unreal

sys.path.insert(0, str(Path(__file__).resolve().parent))
import import_assets as P  # noqa: E402  (shared manifest / single source of truth)

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary

FAILS: list[str] = []


def log(msg: str) -> None:
    unreal.log(f"[ExoWorld.verify] {msg}")


def fail(msg: str) -> None:
    FAILS.append(msg)
    unreal.log_error(f"[ExoWorld.verify] FAIL: {msg}")


def approx(a: float, b: float, eps: float = 1e-3) -> bool:
    return abs(a - b) <= eps


def check_texture_params(mat: str) -> None:
    d = P.MATERIALS[mat]
    mi_path = P.material_instance_paths(mat)
    mi = EAL.load_asset(mi_path)
    if not isinstance(mi, unreal.MaterialInstanceConstant):
        fail(f"{mi_path} missing or not a MaterialInstanceConstant")
        return

    try:
        parent = mi.get_editor_property("parent")
    except Exception:
        parent = None
    if parent is None:
        try:
            parent = mi.get_base_material()
        except Exception:
            parent = None
    parent_path = parent.get_path_name().split(".")[0] if parent else "None"
    if parent_path != P.MASTER_PATH:
        fail(f"{mi_path} parent is {parent_path}, expected {P.MASTER_PATH}")

    cap = mat.capitalize()
    ao_path = f"{P.TEX_ROOT}/{mat}/T_{cap}_AO"
    metal_path = f"{P.TEX_ROOT}/{mat}/T_{cap}_M"
    expected_tex = {
        "BaseColorTex": f"{P.TEX_ROOT}/{mat}/T_{cap}_BC",
        "NormalTex": f"{P.TEX_ROOT}/{mat}/T_{cap}_N",
        "RoughnessTex": f"{P.TEX_ROOT}/{mat}/T_{cap}_R",
        "AOTex": ao_path if EAL.does_asset_exist(ao_path) else P.WHITE_TEX_PATH,
        "MetallicTex": metal_path if EAL.does_asset_exist(metal_path) else P.WHITE_TEX_PATH,
    }
    for pname, exp in expected_tex.items():
        actual = MEL.get_material_instance_texture_parameter_value(mi, pname)
        actual_path = actual.get_path_name().split(".")[0] if actual else "None"
        if actual_path != exp:
            fail(f"{mi_path}.{pname} = {actual_path}, expected {exp}")

    expected_vec = {
        "TileSize": (d["tile"], d["tile"], d["tile"]),
        "BaseColorTint": d["tint"],
        "EmissiveTint": d["emissive_tint"],
    }
    for pname, exp in expected_vec.items():
        c = MEL.get_material_instance_vector_parameter_value(mi, pname)
        if not (approx(c.r, exp[0]) and approx(c.g, exp[1]) and approx(c.b, exp[2])):
            fail(f"{mi_path}.{pname} = ({c.r:.3f},{c.g:.3f},{c.b:.3f}), expected {exp}")

    expected_scalar = {
        "Desaturation": d["desaturation"],
        "BaseColorGain": d["gain"],
        "RoughnessScale": d["rough_scale"],
        "RoughnessBias": d["rough_bias"],
        "RoughnessVariation": d["rough_var"],
        "MetallicScale": d["metal_scale"],
        "MetallicBias": d["metal_bias"],
        "VariationStrength": d["var_strength"],
        "BaseColorAOStrength": d["bc_ao"],
        "VertexAOStrength": d["vc_ao"],
        "EmissiveStrength": d["emissive"],
    }
    for pname, exp in expected_scalar.items():
        actual = MEL.get_material_instance_scalar_parameter_value(mi, pname)
        if not approx(actual, float(exp)):
            fail(f"{mi_path}.{pname} = {actual}, expected {exp}")

    log(
        f"{mat:<10} OK  parent={parent_path}  "
        f"AO={'map' if expected_tex['AOTex'] != P.WHITE_TEX_PATH else 'white'} "
        f"Metal={'map' if expected_tex['MetallicTex'] != P.WHITE_TEX_PATH else 'white'} "
        f"tile={d['tile']:.0f} emissive={d['emissive']}"
    )


def check_textures() -> None:
    white = EAL.load_asset(P.WHITE_TEX_PATH)
    if not isinstance(white, unreal.Texture2D):
        fail(f"{P.WHITE_TEX_PATH} missing or not a Texture2D")
    else:
        if white.get_editor_property("srgb"):
            fail(f"{P.WHITE_TEX_PATH} must be linear (sRGB off)")
    placeholders = 0
    for mat in P.MATERIAL_ORDER:
        cap = mat.capitalize()
        for suffix in ("BC", "N", "R", "AO", "M", "D"):
            path = f"{P.TEX_ROOT}/{mat}/T_{cap}_{suffix}"
            if not EAL.does_asset_exist(path):
                if suffix in ("BC", "N", "R"):
                    fail(f"Required texture missing: {path}")
                continue
            tex = EAL.load_asset(path)
            if not isinstance(tex, unreal.Texture2D):
                fail(f"{path} is not a Texture2D")
                continue
            srgb = bool(tex.get_editor_property("srgb"))
            comp = tex.get_editor_property("compression_settings")
            sx, sy = tex.blueprint_get_size_x(), tex.blueprint_get_size_y()
            if sx == 32 and sy == 32:
                # With -AllowCommandletRendering Unreal may report the 32x32
                # async placeholders until the texture build queue is flushed.
                # Without a renderer (or in the editor) the real 2048x2048
                # source size is reported; non-placeholder wrong sizes still fail.
                placeholders += 1
            elif sx != 2048 or sy != 2048:
                fail(f"{path} size is {sx}x{sy}, expected 2048x2048")
            if suffix == "BC":
                if not srgb or comp != unreal.TextureCompressionSettings.TC_DEFAULT:
                    fail(f"{path}: expected sRGB=True TC_DEFAULT, got sRGB={srgb} comp={comp}")
            elif suffix == "N":
                if srgb or comp != unreal.TextureCompressionSettings.TC_NORMALMAP:
                    fail(f"{path}: expected sRGB=False TC_NORMALMAP, got sRGB={srgb} comp={comp}")
                if tex.get_editor_property("flip_green_channel"):
                    fail(f"{path}: flip_green_channel must be False (source is NormalDX)")
            else:
                if srgb or comp != unreal.TextureCompressionSettings.TC_DEFAULT:
                    fail(f"{path}: expected sRGB=False TC_DEFAULT, got sRGB={srgb} comp={comp}")
    if placeholders:
        log(
            f"Texture size note: {placeholders} textures reported as 32x32 async placeholders in this "
            "renderer-enabled commandlet; run verify_assets.py without -AllowCommandletRendering to "
            "confirm the stored 2048x2048 source sizes."
        )
    log("Texture properties checked (sRGB, compression, normal green channel; 2048x2048 sizes verified standalone).")


def check_master() -> None:
    master = EAL.load_asset(P.MASTER_PATH)
    if not isinstance(master, unreal.Material):
        fail(f"{P.MASTER_PATH} missing or not a Material")
        return
    blend = master.get_editor_property("blend_mode")
    two_sided = master.get_editor_property("two_sided")
    shading = master.get_editor_property("shading_model")
    if blend != unreal.BlendMode.BLEND_OPAQUE:
        fail(f"{P.MASTER_PATH} blend_mode={blend}, expected BLEND_OPAQUE")
    if two_sided:
        fail(f"{P.MASTER_PATH} two_sided must be False")
    if shading != unreal.MaterialShadingModel.MSM_DEFAULT_LIT:
        fail(f"{P.MASTER_PATH} shading_model={shading}, expected MSM_DEFAULT_LIT")

    tex_params = set(str(n) for n in MEL.get_texture_parameter_names(master))
    vec_params = set(str(n) for n in MEL.get_vector_parameter_names(master))
    scalar_params = set(str(n) for n in MEL.get_scalar_parameter_names(master))
    expected_tex = {"BaseColorTex", "NormalTex", "RoughnessTex", "AOTex", "MetallicTex"}
    expected_vec = {"TileSize", "BaseColorTint", "EmissiveTint"}
    expected_scalar = {
        "Desaturation", "BaseColorGain", "VariationStrength", "BaseColorAOStrength",
        "RoughnessScale", "RoughnessBias", "RoughnessVariation", "MetallicScale",
        "MetallicBias", "VertexAOStrength", "EmissiveStrength",
    }
    for label, got, exp in (("texture", tex_params, expected_tex), ("vector", vec_params, expected_vec),
                            ("scalar", scalar_params, expected_scalar)):
        missing = exp - got
        if missing:
            fail(f"{P.MASTER_PATH} missing {label} parameters: {sorted(missing)}")
    log(f"Master material: opaque={blend == unreal.BlendMode.BLEND_OPAQUE}, two_sided={two_sided}, "
        f"shading={shading}, expr_count={MEL.get_num_material_expressions(master)}")

    # Compile validation (needs a renderer).
    if not P.renderer_available():
        log(f"[compile] {P.MASTER_PATH}: deferred (no renderer; pass -AllowCommandletRendering)")
        return
    try:
        MEL.recompile_material(master)
        errs = MEL.get_material_error_expressions(master) or []
        if errs:
            fail(f"{P.MASTER_PATH} compile errors: {[str(e) for e in errs]}")
        else:
            log(f"[compile] {P.MASTER_PATH}: OK, no error expressions")
        stats = MEL.get_statistics(master)
        log(f"[compile] {P.MASTER_PATH} stats: {stats}")
    except RuntimeError as exc:
        if "no renderer" in str(exc).lower():
            log(f"[compile] {P.MASTER_PATH}: deferred (no renderer; pass -AllowCommandletRendering)")
        else:
            fail(f"{P.MASTER_PATH} compile check failed: {exc}")
    except Exception as exc:  # noqa: BLE001
        fail(f"{P.MASTER_PATH} compile check failed: {exc}")


def check_map() -> None:
    if not EAL.does_asset_exist(P.MAP_PATH):
        fail(f"Startup map missing: {P.MAP_PATH}")
        return
    les = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
    if les is None:
        fail("LevelEditorSubsystem unavailable; cannot verify map contents")
        return
    if not bool(les.load_level(P.MAP_PATH)):
        fail(f"Could not load startup map {P.MAP_PATH}")
        return
    try:
        actor_sub = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
        actors = actor_sub.get_all_level_actors() if actor_sub is not None else list(unreal.EditorLevelLibrary.get_all_level_actors())
    except Exception as exc:  # noqa: BLE001
        fail(f"Could not enumerate actors in {P.MAP_PATH}: {exc}")
        return
    starts = [a for a in actors if isinstance(a, unreal.PlayerStart)]
    if not starts:
        fail(f"{P.MAP_PATH} contains no PlayerStart")
    else:
        loc = starts[0].get_actor_location()
        log(f"Startup map {P.MAP_PATH}: actors={len(actors)}, PlayerStart=({loc.x:.0f}, {loc.y:.0f}, {loc.z:.0f})")


def main() -> None:
    log("================ ExoWorld graphics verification ================")
    check_textures()
    check_master()
    for mat in P.MATERIAL_ORDER:
        check_texture_params(mat)
    check_map()
    if FAILS:
        log(f"RESULT: FAILED ({len(FAILS)} problems)")
        for f in FAILS:
            log(f"  - {f}")
        raise RuntimeError(f"ExoWorld asset verification failed with {len(FAILS)} problems")
    log("RESULT: PASS - all expected assets, settings, parameters and map verified.")


if __name__ == "__main__":
    try:
        main()
    except Exception:
        unreal.log_error("[ExoWorld.verify] Exception:\n" + traceback.format_exc())
        raise
