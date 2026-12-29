# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.8 VISUAL (Agent VISUAL-CINE) - cinematic look asset pipeline (idempotent, UE 5.9 editor Python).

Run (headless):
    powershell -ExecutionPolicy Bypass -File Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\cine\\build_cine_assets.py -LogName build_cine

Sources (CC0, Poly Haven, latlong .hdr):
    SourceArt/Cine/kloppenheim_06_puresky_2k.hdr   -> /Game/Exo/Cine/T_ExoHDRDay     (TextureCube, 1024 faces, BC6H)
    SourceArt/Cine/venice_sunset_2k.hdr            -> /Game/Exo/Cine/T_ExoHDRSunset  (TextureCube, 1024 faces, BC6H)

Builds (all under /Game/Exo/Cine, added to DirectoriesToAlwaysCook in Config/DefaultGame.ini):
    T_ExoHDRDay        TextureCube HDRI (daytime sky with clouds)
    T_ExoHDRSunset     TextureCube HDRI (golden hour / sunset sky)
    M_ExoCineSky       Unlit opaque two-sided sky dome material: samples both HDR cubes along the view ray, sky rotation
                       (YawDeg / PitchDeg), SunsetBlend, Brightness, Tint, Saturation. Driven per time of day by
                       AExoHDRBackdrop (MID). Follows the UE HDRIBackdrop technique (inverted sphere + unlit cubemap).
    PP_ExoCineLens     Post-process material (Blendable Location = Scene Color After Tonemapping): aspect-corrected
                       radial barrel / fisheye distortion (FisheyeK), optional edge chromatic aberration (ChromaK),
                       samples PostProcessInput0 at the remapped UVs (SceneTexture Coordinates pin).

Report: SourceArt/Cine/build_report.json + Saved/cine_tools/build_report.json
"""
from __future__ import annotations

import hashlib
import json
import time
import traceback
from pathlib import Path

import unreal

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
ASSET_TOOLS = unreal.AssetToolsHelpers.get_asset_tools()
MP = unreal.MaterialProperty
BM = unreal.BlendMode
SM_TYPE = unreal.MaterialShadingModel
ST = unreal.MaterialSamplerType

ROOT = Path(__file__).resolve().parents[2]
SRC_DIR = ROOT / "SourceArt" / "Cine"
REPORT_MIRROR = ROOT / "Saved" / "cine_tools" / "build_report.json"
CINE_DIR = "/Game/Exo/Cine"
DAY_TEX = f"{CINE_DIR}/T_ExoHDRDay"
SUNSET_TEX = f"{CINE_DIR}/T_ExoHDRSunset"
SKY_MAT = f"{CINE_DIR}/M_ExoCineSky"
LENS_MAT = f"{CINE_DIR}/PP_ExoCineLens"
MAX_CUBE_SIZE = 1024  # cube faces 1024x1024 (BC6H) -> ~8 MB per cooked cube; source latlong stays 2k in SourceArt

ERRORS: list[str] = []
WARNINGS: list[str] = []
REPORT: dict = {"textures": [], "materials": {}, "warnings": []}


def log(msg: str) -> None:
    unreal.log(f"[ExoCineBuild] {msg}")


def warn(msg: str) -> None:
    WARNINGS.append(msg)
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoCineBuild] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    unreal.log_error(f"[ExoCineBuild] {msg}")


def save_asset(obj, label: str) -> bool:
    last = None
    for attempt in range(4):
        try:
            if EAL.save_loaded_asset(obj, False):
                return True
        except Exception as exc:  # noqa: BLE001
            last = exc
        time.sleep(1.2 + attempt * 1.5)
    error(f"Failed to save {label}: {last}")
    return False


def enum_get(enum_cls, *names):
    for n in names:
        if hasattr(enum_cls, n):
            return getattr(enum_cls, n)
    return None


def prop_safe(obj, name):
    try:
        return obj.get_editor_property(name)
    except Exception:  # noqa: BLE001
        return None


def set_prop_safe(obj, name, value) -> bool:
    try:
        obj.set_editor_property(name, value)
        return True
    except Exception as exc:  # noqa: BLE001
        warn(f"set {type(obj).__name__}.{name} = {value!r} failed: {exc}")
        return False


# ===========================================================================
# 1. TextureCube import (latlong .hdr -> TextureCube, HDR compressed)
# ===========================================================================
def import_hdr_cube(file_name: str, dest_name: str, dest_path: str):
    src = SRC_DIR / file_name
    if not src.is_file():
        raise RuntimeError(f"Missing {src} (download the Poly Haven CC0 HDRI into SourceArt/Cine)")
    manifest_path = SRC_DIR / ".import_manifest.json"
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except Exception:  # noqa: BLE001
        manifest = {}
    key = f"{dest_name}:{MAX_CUBE_SIZE}"
    digest = hashlib.md5(src.read_bytes() + str(MAX_CUBE_SIZE).encode()).hexdigest()
    existing = None
    try:
        if EAL.does_asset_exist(dest_path):
            existing = EAL.load_asset(dest_path)
    except Exception:  # noqa: BLE001
        existing = None
    if isinstance(existing, unreal.TextureCube) and manifest.get(key) == digest:
        try:
            if int(existing.get_editor_property("max_texture_size")) == MAX_CUBE_SIZE:
                REPORT["textures"].append({"path": dest_path, "reused": True, "class": "TextureCube"})
                log(f"Reused {dest_path} (unchanged source)")
                return existing
        except Exception:  # noqa: BLE001
            pass
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", CINE_DIR)
    task.set_editor_property("destination_name", dest_name)
    task.set_editor_property("automated", True)
    task.set_editor_property("replace_existing", True)
    task.set_editor_property("replace_existing_settings", True)
    task.set_editor_property("save", False)
    try:
        task.set_editor_property("async_", False)
    except Exception:  # noqa: BLE001
        pass
    ASSET_TOOLS.import_asset_tasks([task])
    tex = EAL.load_asset(dest_path)
    if not isinstance(tex, unreal.TextureCube):
        raise RuntimeError(f"Expected TextureCube at {dest_path}, got {type(tex).__name__ if tex else None}")
    set_prop_safe(tex, "compression_settings", enum_get(unreal.TextureCompressionSettings, "TC_HDR_COMPRESSED") or 10)
    set_prop_safe(tex, "srgb", False)
    set_prop_safe(tex, "never_stream", True)
    set_prop_safe(tex, "max_texture_size", MAX_CUBE_SIZE)
    lg = enum_get(unreal.TextureGroup, "TEXTUREGROUP_SKYBOX")
    if lg is not None:
        set_prop_safe(tex, "lod_group", lg)
    mg = enum_get(unreal.TextureMipGenSettings, "TMGS_FROM_TEXTURE_GROUP")
    if mg is not None:
        set_prop_safe(tex, "mip_gen_settings", mg)
    if not save_asset(tex, dest_path):
        raise RuntimeError(f"Could not save {dest_path}")
    manifest[key] = digest
    try:
        manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    except Exception:  # noqa: BLE001
        pass
    REPORT["textures"].append({"path": dest_path, "reused": False, "class": type(tex).__name__})
    log(f"Imported {dest_path} as {type(tex).__name__} from {file_name}")
    return tex


# ===========================================================================
# 2. Material graph helper (same pattern as Scripts/sky/build_sky_assets.py)
# ===========================================================================
class Graph:
    def __init__(self, material):
        self.material = material

    def expr(self, suffix: str, x: int, y: int, **props):
        cls = getattr(unreal, f"MaterialExpression{suffix}")
        node = MEL.create_material_expression(self.material, cls, x, y)
        if node is None:
            raise RuntimeError(f"create_material_expression failed for MaterialExpression{suffix}")
        for key, value in props.items():
            try:
                node.set_editor_property(key, value)
            except Exception as exc:  # noqa: BLE001
                raise RuntimeError(f"Failed to set MaterialExpression{suffix}.{key}: {exc}") from exc
        return node

    def custom(self, x: int, y: int, code: str, inputs: list, out_type: str = "FLOAT1", desc: str = ""):
        node = self.expr("Custom", x, y)
        node.set_editor_property("code", code)
        node.set_editor_property("output_type", getattr(unreal.CustomMaterialOutputType, f"CMOT_{out_type}"))
        ci = []
        for n in inputs:
            c = unreal.CustomInput()
            c.set_editor_property("input_name", n)
            ci.append(c)
        node.set_editor_property("inputs", ci)
        if desc:
            try:
                node.set_editor_property("description", desc)
            except Exception:  # noqa: BLE001
                pass
        return node

    def link(self, src, outputs, dst, input_names):
        outs = [outputs] if isinstance(outputs, str) else list(outputs)
        ins = [input_names] if isinstance(input_names, str) else list(input_names)
        for i in ins:
            for o in outs:
                try:
                    if MEL.connect_material_expressions(src, o, dst, i):
                        return o
                except Exception:  # noqa: BLE001
                    continue
        raise RuntimeError(f"connect_material_expressions failed: {src.get_name()} {outs} -> {dst.get_name()}{ins}")

    def out(self, src, outputs, prop):
        outs = [outputs] if isinstance(outputs, str) else list(outputs)
        for o in outs:
            try:
                if MEL.connect_material_property(src, o, prop):
                    return o
            except Exception:  # noqa: BLE001
                continue
        raise RuntimeError(f"connect_material_property failed: {src.get_name()} {outs} -> {prop}")

    def scalar(self, name: str, default: float, x: int, y: int):
        return self.expr("ScalarParameter", x, y, parameter_name=name, default_value=float(default))

    def vector(self, name: str, rgb, x: int, y: int):
        return self.expr("VectorParameter", x, y, parameter_name=name,
                         default_value=unreal.LinearColor(float(rgb[0]), float(rgb[1]), float(rgb[2]), 1.0))


def create_or_load_material(name: str, path: str):
    mat = None
    try:
        if EAL.does_asset_exist(path):
            mat = EAL.load_asset(path)
    except Exception:  # noqa: BLE001
        mat = None
    if mat is not None and not isinstance(mat, unreal.Material):
        raise RuntimeError(f"{path} exists but is not a Material")
    if mat is None:
        mat = ASSET_TOOLS.create_asset(name, CINE_DIR, unreal.Material, unreal.MaterialFactoryNew())
        if mat is None:
            raise RuntimeError(f"Could not create {path}")
    MEL.delete_all_material_expressions(mat)
    return mat


def compile_and_report(mat, path: str, do_compile: bool, key: str, extra: dict | None = None):
    info = {
        "path": path,
        "domain": str(prop_safe(mat, "material_domain")),
        "blend_mode": str(prop_safe(mat, "blend_mode")),
        "shading_model": str(prop_safe(mat, "shading_model")),
        "two_sided": bool(prop_safe(mat, "two_sided")),
        "blendable_location": str(prop_safe(mat, "blendable_location")),
    }
    if extra:
        info.update(extra)
    info["compile_errors"] = []
    if do_compile:
        try:
            MEL.recompile_material(mat)
            errs = [str(e) for e in (MEL.get_material_error_expressions(mat) or [])]
            info["compile_errors"] = errs
            if errs:
                error(f"{path} compile errors ({len(errs)}): {errs[:6]}")
            else:
                st = MEL.get_statistics(mat)
                info["stats"] = {
                    "vertex_instructions": int(getattr(st, "num_vertex_shader_instructions", -1)),
                    "pixel_instructions": int(getattr(st, "num_pixel_shader_instructions", -1)),
                    "samplers": int(getattr(st, "num_samplers", -1)),
                    "pixel_texture_samples": int(getattr(st, "num_pixel_texture_samples", -1)),
                }
                log(f"[compile] {path}: OK errors=0 stats={info['stats']}")
        except Exception as exc:  # noqa: BLE001
            error(f"{path} compile check failed: {exc}")
    REPORT["materials"][key] = info
    save_asset(mat, path)


# ===========================================================================
# 3. M_ExoCineSky - HDR cubemap sky dome (HDRIBackdrop technique: inverted sphere + unlit TextureCube)
# ===========================================================================
HLSL_SKY_DIR = """// Outward view ray (CameraVectorWS points pixel -> camera), rotated by the sky orientation.
float3 d = normalize(-ViewDir);
float yaw = radians(YawDeg);
float pitch = radians(PitchDeg);
float cy = cos(yaw), sy = sin(yaw);
d = float3(d.x * cy - d.y * sy, d.x * sy + d.y * cy, d.z);
float cp = cos(pitch), sp = sin(pitch);
d = float3(d.x, d.y * cp - d.z * sp, d.y * sp + d.z * cp);
return d;"""

HLSL_SKY_COMPOSE = """// Blend the two HDR cubemaps (day / sunset), saturate/de-saturate slightly, then apply radiance scale + tint.
float3 col = lerp(Day.rgb, Sunset.rgb, saturate(SunsetBlend));
float lum = dot(col, float3(0.2126, 0.7152, 0.0722));
col = lerp(float3(lum, lum, lum), col, Saturation);
col = max(col, float3(0.0, 0.0, 0.0)) * Brightness * Tint.rgb;
return col;"""


def build_sky_material(day_tex, sunset_tex, do_compile: bool):
    mat = create_or_load_material("M_ExoCineSky", SKY_MAT)
    set_prop_safe(mat, "material_domain", enum_get(unreal.MaterialDomain, "MD_SURFACE") or 0)
    set_prop_safe(mat, "blend_mode", BM.BLEND_OPAQUE)
    set_prop_safe(mat, "shading_model", enum_get(SM_TYPE, "MSM_UNLIT") or SM_TYPE.MSM_DEFAULT_LIT)
    set_prop_safe(mat, "two_sided", True)
    set_prop_safe(mat, "used_with_static_mesh", True)
    set_prop_safe(mat, "cast_dynamic_shadow_as_masked", False)
    set_prop_safe(mat, "disable_depth_test", False)
    set_prop_safe(mat, "allow_front_layer_translucency", False)

    g = Graph(mat)
    cpos = g.expr("CameraVectorWS", -2600, -300)
    p_yaw = g.scalar("YawDeg", 0.0, -2600, -120)
    p_pitch = g.scalar("PitchDeg", 0.0, -2600, -50)
    p_sunset = g.scalar("SunsetBlend", 0.0, -2600, 20)
    p_bright = g.scalar("Brightness", 1200.0, -2600, 90)
    p_sat = g.scalar("Saturation", 1.0, -2600, 160)
    p_tint = g.vector("Tint", (1.0, 1.0, 1.0), -2600, 230)

    c_dir = g.custom(-2100, -320, HLSL_SKY_DIR, ["ViewDir", "YawDeg", "PitchDeg"], "FLOAT3", "Sky View Ray (rotated)")
    g.link(cpos, "", c_dir, "ViewDir")
    g.link(p_yaw, "", c_dir, "YawDeg")
    g.link(p_pitch, "", c_dir, "PitchDeg")

    day = g.expr("TextureSampleParameterCube", -1700, -420, parameter_name="DayCube", texture=day_tex,
                 sampler_type=ST.SAMPLERTYPE_LINEAR_COLOR)
    g.link(c_dir, "", day, ["UVs", "Coordinates"])
    sun = g.expr("TextureSampleParameterCube", -1700, -160, parameter_name="SunsetCube", texture=sunset_tex,
                 sampler_type=ST.SAMPLERTYPE_LINEAR_COLOR)
    g.link(c_dir, "", sun, ["UVs", "Coordinates"])

    c_out = g.custom(-1100, -300, HLSL_SKY_COMPOSE,
                     ["Day", "Sunset", "SunsetBlend", "Saturation", "Brightness", "Tint"], "FLOAT3", "Sky Color")
    g.link(day, ["RGB", "RGBA"], c_out, "Day")
    g.link(sun, ["RGB", "RGBA"], c_out, "Sunset")
    g.link(p_sunset, "", c_out, "SunsetBlend")
    g.link(p_sat, "", c_out, "Saturation")
    g.link(p_bright, "", c_out, "Brightness")
    g.link(p_tint, ["RGB", "RGBA"], c_out, "Tint")
    g.out(c_out, "", MP.MP_EMISSIVE_COLOR)

    c_bc = g.expr("Constant3Vector", -1100, -60, constant=unreal.LinearColor(0.0, 0.0, 0.0, 1.0))
    g.out(c_bc, "", MP.MP_BASE_COLOR)

    try:
        MEL.layout_material_expressions(mat)
    except Exception:  # noqa: BLE001
        pass
    compile_and_report(mat, SKY_MAT, do_compile, "M_ExoCineSky",
                       {"textures": [DAY_TEX, SUNSET_TEX], "parameters": ["YawDeg", "PitchDeg", "SunsetBlend", "Brightness", "Saturation", "Tint"]})
    return mat


# ===========================================================================
# 4. PP_ExoCineLens - post-process fisheye / barrel distortion + edge chromatic aberration
# ===========================================================================
# Aspect-corrected radial coordinate: r2 = 0 at screen centre, exactly 1 at the 4 corners, independent of aspect ratio.
HLSL_LENS_R2 = """float2 c = UV - 0.5;
float2 p = float2(c.x * Aspect, c.y);
float r2 = saturate(dot(p, p) / (0.25 * (Aspect * Aspect + 1.0)));
return r2;"""

# Radial remap for one channel. s(r) = (1 + (K + ChannelOffset) * r2) / (1 + K):
#   centre (r2 = 0): maps centre -> centre;  corner (r2 = 1): s = 1 (corner stays pinned, no out-of-screen sampling);
#   mid radius: s < r, i.e. more scene is squeezed towards the edge (barrel / fisheye), strongest at the screen edge.
HLSL_LENS_UV = """float2 c = UV - 0.5;
float s = (1.0 + (K + ChannelOffset) * r2) / (1.0 + K);
return saturate(0.5 + c * s);"""

HLSL_LENS_COMBINE = """float3 col = float3(R.r, G.g, B.b);
col = max(col, float3(0.0, 0.0, 0.0));
return col;"""


def build_lens_material(do_compile: bool):
    mat = create_or_load_material("PP_ExoCineLens", LENS_MAT)
    bl_after = enum_get(unreal.BlendableLocation, "BL_SCENE_COLOR_AFTER_TONEMAPPING", "BL_AFTER_TONEMAPPING", "BL_SCENE_COLOR_AFTER_TONEMAPPING_DEPRECATED")
    if bl_after is None:
        raise RuntimeError("BlendableLocation AfterTonemapping enum value not found")
    set_prop_safe(mat, "material_domain", enum_get(unreal.MaterialDomain, "MD_POST_PROCESS"))
    set_prop_safe(mat, "blendable_location", bl_after)
    set_prop_safe(mat, "blend_mode", BM.BLEND_OPAQUE)
    set_prop_safe(mat, "shading_model", enum_get(SM_TYPE, "MSM_UNLIT") or SM_TYPE.MSM_DEFAULT_LIT)
    set_prop_safe(mat, "two_sided", False)
    try:
        mat.set_editor_property("is_blendable", True)
        mat.set_editor_property("blendable_priority", 0)
    except Exception as exc:  # noqa: BLE001
        warn(f"blendable props: {exc}")

    g = Graph(mat)
    spos = g.expr("ScreenPosition", -3000, -420)
    p_aspect = g.scalar("Aspect", 1.7777778, -3000, -240)
    p_k = g.scalar("FisheyeK", 0.03, -3000, -170)
    p_chroma = g.scalar("ChromaK", 0.0, -3000, -100)

    c_r2 = g.custom(-2550, -420, HLSL_LENS_R2, ["UV", "Aspect"], "FLOAT1", "Lens Normalized Radius^2")
    g.link(spos, ["ViewportUV", "ViewportUV0", ""], c_r2, "UV")
    g.link(p_aspect, "", c_r2, "Aspect")

    p_zero = g.expr("Constant", -3000, 20, r=0.0)
    p_chroma_neg = g.expr("Multiply", -2750, 20)
    g.link(p_chroma, "", p_chroma_neg, "A")
    g.link(p_zero, "", p_chroma_neg, "B")

    channels = []
    for i, (label, ch_off) in enumerate((("G", p_zero), ("R", p_chroma), ("B", p_chroma_neg))):
        y = -330 + i * 150
        uv_off = g.custom(-2100, y, HLSL_LENS_UV, ["UV", "Aspect", "K", "ChannelOffset", "r2"], "FLOAT2", f"Lens UV {label}")
        g.link(spos, ["ViewportUV", "ViewportUV0", ""], uv_off, "UV")
        g.link(p_aspect, "", uv_off, "Aspect")
        g.link(p_k, "", uv_off, "K")
        g.link(ch_off, ["", "R"], uv_off, "ChannelOffset")
        g.link(c_r2, "", uv_off, "r2")
        st = g.expr("SceneTexture", -1500, y, scene_texture_id=enum_get(unreal.SceneTextureId, "PPI_POST_PROCESS_INPUT0"))
        for pin in ("Coordinates", "UVs", "UV"):
            try:
                if MEL.connect_material_expressions(uv_off, "", st, pin):
                    break
            except Exception:  # noqa: BLE001
                continue
        else:
            raise RuntimeError("SceneTexture Coordinates pin link failed")
        channels.append(st)

    st_r, st_g, st_b = channels[1], channels[0], channels[2]
    c_col = g.custom(-900, -160, HLSL_LENS_COMBINE, ["R", "G", "B"], "FLOAT3", "Lens Combine")
    g.link(st_r, ["Color", "RGB", "RGBA", ""], c_col, "R")
    g.link(st_g, ["Color", "RGB", "RGBA", ""], c_col, "G")
    g.link(st_b, ["Color", "RGB", "RGBA", ""], c_col, "B")
    g.out(c_col, "", MP.MP_EMISSIVE_COLOR)
    p_op = g.expr("Constant", -900, 60, r=1.0)
    g.out(p_op, "", MP.MP_OPACITY)

    try:
        MEL.layout_material_expressions(mat)
    except Exception:  # noqa: BLE001
        pass
    compile_and_report(mat, LENS_MAT, do_compile, "PP_ExoCineLens",
                       {"blendable_location": str(bl_after), "parameters": ["Aspect", "FisheyeK", "ChromaK"]})
    return mat


def write_report() -> None:
    REPORT["errors"] = ERRORS
    data = json.dumps(REPORT, indent=2)
    for target in (SRC_DIR / "build_report.json", REPORT_MIRROR):
        try:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(data, encoding="utf-8")
        except Exception as exc:  # noqa: BLE001
            unreal.log_warning(f"[ExoCineBuild] could not write {target}: {exc}")


def main() -> None:
    t0 = time.time()
    do_compile = "-AllowCommandletRendering" in unreal.SystemLibrary.get_command_line()
    if not do_compile:
        warn("Running without -AllowCommandletRendering: material compile check skipped")
    EAL.make_directory(CINE_DIR)
    day_tex = import_hdr_cube("kloppenheim_06_puresky_2k.hdr", "T_ExoHDRDay", DAY_TEX)
    sunset_tex = import_hdr_cube("venice_sunset_2k.hdr", "T_ExoHDRSunset", SUNSET_TEX)
    build_sky_material(day_tex, sunset_tex, do_compile=do_compile)
    build_lens_material(do_compile=do_compile)
    # Verification: load-check every produced asset by its runtime path.
    verify = {}
    for p, cls in ((DAY_TEX, unreal.TextureCube), (SUNSET_TEX, unreal.TextureCube), (SKY_MAT, unreal.Material), (LENS_MAT, unreal.Material)):
        try:
            a = unreal.load_asset(p)
            verify[p] = {"loaded": a is not None, "class": type(a).__name__ if a else None, "ok": isinstance(a, cls)}
        except Exception as exc:  # noqa: BLE001
            verify[p] = {"loaded": False, "error": str(exc), "ok": False}
        if not verify[p].get("ok"):
            error(f"verify failed for {p}: {verify[p]}")
        else:
            log(f"[verify] {p}: {verify[p]['class']} OK")
    REPORT["verify"] = verify
    REPORT["seconds"] = round(time.time() - t0, 2)
    write_report()
    log(f"Done in {REPORT['seconds']} s, errors={len(ERRORS)} warnings={len(WARNINGS)}")
    for e in ERRORS:
        unreal.log_error(f"[ExoCineBuild] ERROR: {e}")


try:
    main()
except Exception:
    err = traceback.format_exc()
    ERRORS.append(err)
    unreal.log_error(f"[ExoCineBuild] FATAL: {err}")
    write_report()
    raise
