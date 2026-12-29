# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent SKY) - sky asset pipeline (idempotent, UE 5.9 editor Python).

Run:
    powershell -ExecutionPolicy Bypass -File Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\sky\\build_sky_assets.py -LogName build_sky

Prerequisites: python Scripts/sky/gen_sky_assets.py  (SourceArt/Sky/T_SkyStars.png, T_CloudNoise.png, *.gltf)

Builds (all under /Game/Sky, which is in DirectoriesToAlwaysCook):
  T_SkyStars     4096x2048 sRGB equirect star field (U wrap, V clamp)
  T_CloudNoise   512x512 linear RGBA tiling cloud noise
  M_SkyStars     Unlit + Additive + TwoSided star dome material, NO translucency fog; equirect lookup from the view
                 ray, horizon fade, subtle twinkle, StarIntensity scalar (driven by the night amount)
  M_MountainFog  Unlit + Translucent + TwoSided soft mountain mist (radial limb, world noise breakup, depth fade,
                 near fade, light-grey MinEmissive floor, MaxOpacity cap) - used by AExoMountainFog MIDs
  SM_SkyDome     UV sphere radius 100 cm (scaled to an 80 km dome in C++), material slot M_SkyStars
  SM_FogPuff     UV sphere radius 50 cm (scaled to 20-90 m fog banks), material slot M_MountainFog
  MI_ExoClouds   MaterialInstanceConstant of /Engine/EngineSky/VolumetricClouds/m_SimpleVolumetricCloud_Inst tuned
                 for ExoWorld (coverage / density / albedo)
Report: SourceArt/Sky/build_report.json + Saved/sky_tools/build_report.json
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
SRC_DIR = ROOT / "SourceArt" / "Sky"
REPORT_MIRROR = ROOT / "Saved" / "sky_tools" / "build_report.json"
SKY_DIR = "/Game/Sky"
STARS_TEX = f"{SKY_DIR}/T_SkyStars"
NOISE_TEX = f"{SKY_DIR}/T_CloudNoise"
STARS_MAT = f"{SKY_DIR}/M_SkyStars"
FOG_MAT = f"{SKY_DIR}/M_MountainFog"
MOON_MAT = f"{SKY_DIR}/M_MoonDisc"
DOME_MESH = f"{SKY_DIR}/SM_SkyDome"
PUFF_MESH = f"{SKY_DIR}/SM_FogPuff"
CLOUD_MI = f"{SKY_DIR}/MI_ExoClouds"
ENGINE_CLOUD_PARENT = "/Engine/EngineSky/VolumetricClouds/m_SimpleVolumetricCloud_Inst"

ERRORS: list[str] = []
WARNINGS: list[str] = []
REPORT: dict = {"textures": [], "materials": {}, "meshes": {}, "cloud_mi": {}, "warnings": []}


def log(msg: str) -> None:
    unreal.log(f"[ExoSkyBuild] {msg}")


def warn(msg: str) -> None:
    WARNINGS.append(msg)
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoSkyBuild] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    unreal.log_error(f"[ExoSkyBuild] {msg}")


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
# 1. Textures
# ===========================================================================
def import_texture(file_name: str, dest_name: str, srgb: bool, linear: bool):
    src = SRC_DIR / file_name
    if not src.is_file():
        raise RuntimeError(f"Missing {src}; run python Scripts/sky/gen_sky_assets.py")
    dest_path = f"{SKY_DIR}/{dest_name}"
    manifest_path = SRC_DIR / ".import_manifest.json"
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except Exception:  # noqa: BLE001
        manifest = {}
    digest = hashlib.md5(src.read_bytes()).hexdigest()
    existing = None
    try:
        if EAL.does_asset_exist(dest_path):
            existing = EAL.load_asset(dest_path)
    except Exception:  # noqa: BLE001
        existing = None
    if isinstance(existing, unreal.Texture2D) and manifest.get(dest_name) == digest:
        tex = existing
        REPORT["textures"].append({"path": dest_path, "reused": True, "size": [int(tex.blueprint_get_size_x()), int(tex.blueprint_get_size_y())]})
        log(f"Reused {dest_path} (unchanged source)")
        return tex
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", SKY_DIR)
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
    if not isinstance(tex, unreal.Texture2D):
        raise RuntimeError(f"Texture import failed: {dest_path}")
    tex.set_editor_property("srgb", bool(srgb))
    tex.set_editor_property("never_stream", True)
    tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
    tex.set_editor_property("flip_green_channel", False)
    tex.set_editor_property("compression_no_alpha", not linear)
    lg = enum_get(unreal.TextureGroup, "TEXTUREGROUP_SKYBOX", "TEXTUREGROUP_WORLD")
    if lg is not None:
        tex.set_editor_property("lod_group", lg)
    tx = enum_get(unreal.TextureAddress, "TA_WRAP")
    ty = enum_get(unreal.TextureAddress, "TA_CLAMP") if dest_name == "T_SkyStars" else enum_get(unreal.TextureAddress, "TA_WRAP")
    if tx is not None:
        set_prop_safe(tex, "address_x", tx)
    if ty is not None:
        set_prop_safe(tex, "address_y", ty)
    if dest_name == "T_SkyStars":
        # star points: keep the highest mips crisp, no mip sharpening blur
        set_prop_safe(tex, "mip_gen_settings", enum_get(unreal.TextureMipGenSettings, "TMGS_SHARPEN5") or 0)
        set_prop_safe(tex, "lod_bias", 0)
    if not save_asset(tex, dest_path):
        raise RuntimeError(f"Could not save {dest_path}")
    manifest[dest_name] = digest
    try:
        manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    except Exception:  # noqa: BLE001
        pass
    size = [int(tex.blueprint_get_size_x()), int(tex.blueprint_get_size_y())]
    REPORT["textures"].append({"path": dest_path, "reused": False, "size": size})
    log(f"Imported {dest_path} ({size[0]}x{size[1]})")
    return tex


# ===========================================================================
# 2. Material graph helper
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

    def link(self, src, outputs, dst, input_name: str):
        outs = [outputs] if isinstance(outputs, str) else list(outputs)
        for o in outs:
            try:
                if MEL.connect_material_expressions(src, o, dst, input_name):
                    return o
            except Exception:  # noqa: BLE001
                continue
        raise RuntimeError(f"connect_material_expressions failed: {src.get_name()} {outs} -> {dst.get_name()}[{input_name!r}]")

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


def create_or_load_material(name: str, path: str, blend, shading, two_sided: bool, used_static: bool = True):
    mat = None
    try:
        if EAL.does_asset_exist(path):
            mat = EAL.load_asset(path)
    except Exception:  # noqa: BLE001
        mat = None
    if mat is not None and not isinstance(mat, unreal.Material):
        raise RuntimeError(f"{path} exists but is not a Material")
    if mat is None:
        mat = ASSET_TOOLS.create_asset(name, SKY_DIR, unreal.Material, unreal.MaterialFactoryNew())
        if mat is None:
            raise RuntimeError(f"Could not create {path}")
    MEL.delete_all_material_expressions(mat)
    mat.set_editor_property("blend_mode", blend)
    mat.set_editor_property("shading_model", shading)
    mat.set_editor_property("two_sided", two_sided)
    mat.set_editor_property("used_with_static_mesh", used_static)
    return mat


def compile_and_report(mat, path: str, do_compile: bool, key: str):
    info = {
        "path": path,
        "shading_model": str(prop_safe(mat, "shading_model")),
        "blend_mode": str(prop_safe(mat, "blend_mode")),
        "two_sided": bool(prop_safe(mat, "two_sided")),
        "domain": str(prop_safe(mat, "material_domain")),
        "use_translucency_vertex_fog": bool(prop_safe(mat, "use_translucency_vertex_fog")),
    }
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
# 3. M_SkyStars
# ===========================================================================
HLSL_STAR_UV = """// Equirectangular lookup from the outward view ray (CameraVectorWS points pixel -> camera, so flip it).
float3 d = normalize(-ViewDir);
float lon = atan2(d.y, d.x);
float lat = asin(clamp(d.z, -1.0, 1.0));
return float2(frac(lon / 6.28318530718 + 0.5), 0.5 - lat / 3.14159265359);"""

HLSL_STAR_FADE = """// Fade the stars out near / below the horizon (atmosphere + terrain glow + haze hide them in reality).
return smoothstep(0.0, max(HorizonFade, 0.001), ViewDir.z);"""

HLSL_STAR_TWINKLE = """// Subtle per-direction twinkle (no per-star data needed: a smooth hash of the view ray drives the phase).
float h = dot(ViewDir, float3(37.0, 91.0, 53.0));
float tw = 0.5 + 0.5 * sin(Time * 2.7 + h * 6.0) * sin(Time * 1.9 + h * 2.3 + 1.7);
return 1.0 - TwinkleAmount * tw;"""

HLSL_STAR_EMISSIVE = """// Additive star radiance. StarIntensity is driven by the night amount so the stars fade in as the sun sets.
return Star * (StarIntensity * Fade * Twinkle);"""


def build_star_material(tex, do_compile: bool):
    mat = create_or_load_material("M_SkyStars", STARS_MAT, BM.BLEND_ADDITIVE, enum_get(SM_TYPE, "MSM_UNLIT") or SM_TYPE.MSM_DEFAULT_LIT, True, True)
    # Stars are drawn at 80 km: never let height / volumetric fog touch the dome.
    set_prop_safe(mat, "use_translucency_vertex_fog", False)
    set_prop_safe(mat, "allow_front_layer_translucency", False)
    set_prop_safe(mat, "cast_dynamic_shadow_as_masked", False)
    set_prop_safe(mat, "disable_depth_test", False)
    g = Graph(mat)
    cpos = g.expr("CameraVectorWS", -2600, -300)
    time = g.expr("Time", -2600, -180)
    P_int = g.scalar("StarIntensity", 1.0, -2600, 0)
    P_fade = g.scalar("HorizonFade", 0.07, -2600, 70)
    P_tw = g.scalar("TwinkleAmount", 0.22, -2600, 140)

    c_uv = g.custom(-2100, -320, HLSL_STAR_UV, ["ViewDir"], "FLOAT2", "Star Equirect UV")
    g.link(cpos, "", c_uv, "ViewDir")

    samp = g.expr("TextureSampleParameter2D", -1700, -340, parameter_name="StarsTexture", texture=tex, sampler_type=ST.SAMPLERTYPE_COLOR)
    g.link(c_uv, "", samp, "UVs")

    c_fade = g.custom(-2100, -140, HLSL_STAR_FADE, ["ViewDir", "HorizonFade"], "FLOAT1", "Star Horizon Fade")
    g.link(cpos, "", c_fade, "ViewDir")
    g.link(P_fade, "", c_fade, "HorizonFade")

    c_tw = g.custom(-2100, 40, HLSL_STAR_TWINKLE, ["ViewDir", "Time", "TwinkleAmount"], "FLOAT1", "Star Twinkle")
    g.link(cpos, "", c_tw, "ViewDir")
    g.link(time, "", c_tw, "Time")
    g.link(P_tw, "", c_tw, "TwinkleAmount")

    c_em = g.custom(-1200, -260, HLSL_STAR_EMISSIVE, ["Star", "StarIntensity", "Fade", "Twinkle"], "FLOAT3", "Star Emissive")
    g.link(samp, ["RGB", "RGBA"], c_em, "Star")
    g.link(P_int, "", c_em, "StarIntensity")
    g.link(c_fade, "", c_em, "Fade")
    g.link(c_tw, "", c_em, "Twinkle")
    g.out(c_em, "", MP.MP_EMISSIVE_COLOR)

    try:
        MEL.layout_material_expressions(mat)
    except Exception:  # noqa: BLE001
        pass
    compile_and_report(mat, STARS_MAT, do_compile, "M_SkyStars")
    return mat


# ===========================================================================
# 4. M_MountainFog (soft light-grey mist for AExoMountainFog; same proven graph as M_MistSoft)
# ===========================================================================
HLSL_UV_A = """// World-XY cloud UV drifting with the wind (cm -> UV), coherent across overlapping puffs.
return WorldPos.xy * NoiseScale + float2(0.62, 0.38) * (Time * NoiseSpeed * 3.0);"""
HLSL_UV_B = """// Vertical-plane UV (world X/Y projected + Z) scrolling the other way for a second, wispier layer.
float h = WorldPos.x * 0.62 + WorldPos.y * 0.78;
return float2(h, WorldPos.z * 1.10) * (NoiseScale * 1.9) - float2(Time * NoiseSpeed * 1.6, Time * NoiseSpeed * 0.8);"""
HLSL_RADIAL = """// Soft limb: 1 at the centre of the puff (normal facing the camera), 0 at the silhouette. abs() keeps the
// profile identical for front and back faces, so a two-sided puff looks the same when the camera is inside it.
float3 N = normalize(VertexNormalWS + float3(0.0, 0.0, 0.0001));
float3 V = normalize(CameraPos - WorldPos + float3(0.0, 0.0, 0.0001));
float ndv = saturate(abs(dot(N, V)));
return pow(ndv, SoftPower);"""
HLSL_BREAKUP = """// Soft billowy variation (two world-space noise layers, vertical slice weighted higher so banks read as puffs,
// not streaks). NoiseStrength = 0 -> 1.0.
float c = saturate(nCloud * 0.42 + nVert * 0.58);
float b = 0.38 + 0.74 * smoothstep(0.18, 0.88, c);
return lerp(1.0, b, saturate(NoiseStrength));"""
HLSL_NEAR = """// Near-camera fade: the surface fades out as it gets within a few metres of the lens, so flying / walking into a
// bank never clips or pops.
float t = saturate((PixDepth - Start) / max(End - Start, 1.0));
return t * t * (3.0 - 2.0 * t);"""
HLSL_OPACITY = """// Opacity = soft limb * noise breakup * density * depth fade * near-camera fade * fade alpha, hard-capped
// (MaxOpacity) so overlapping banks never become an opaque blob.
return min(saturate(Radial * Breakup * Density * DF * NearFade * Alpha), MaxOpacity);"""
HLSL_EMISSIVE = """// Unlit colour with a hard MinEmissive floor: no noise / limb value can push the bank darker than MinEmissive,
// so mountain fog is always a light grey veil in daylight (never black smoke). AExoMountainFog MIDs drive Color /
// Brightness / MinEmissive per time of day (warm at dawn/dusk, dim blue-grey at night).
float3 col = Color * (Brightness * (0.90 + 0.14 * Breakup) * (0.90 + 0.10 * Radial));
return max(col, float3(MinEmissive, MinEmissive, MinEmissive));"""


def build_fog_material(tex, do_compile: bool):
    mat = create_or_load_material("M_MountainFog", FOG_MAT, BM.BLEND_TRANSLUCENT, enum_get(SM_TYPE, "MSM_UNLIT") or SM_TYPE.MSM_DEFAULT_LIT, True, True)
    tlm = enum_get(unreal.TranslucencyLightingMode, "TLM_VOLUMETRIC_NON_DIRECTIONAL", "TLM_SURFACE")
    if tlm is not None:
        set_prop_safe(mat, "translucency_lighting_mode", tlm)
    for prop, val in (("cast_dynamic_shadow_as_masked", False), ("allow_front_layer_translucency", True),
                      ("dithered_lod_transition", False), ("use_translucency_vertex_fog", False),
                      ("used_with_instanced_static_meshes", True)):
        set_prop_safe(mat, prop, val)

    g = Graph(mat)
    wn = g.expr("VertexNormalWS", -3400, -900)
    wpos = g.expr("WorldPosition", -3400, -780)
    cpos = g.expr("CameraPositionWS", -3400, -660)
    time = g.expr("Time", -3400, -540)
    pix = g.expr("PixelDepth", -3400, -420)

    # Defaults tuned for 20-90 m fog banks (C++ MIDs override almost everything per bank / time of day).
    P_density = g.scalar("Density", 0.50, -3400, -100)
    P_soft = g.scalar("SoftPower", 1.7, -3400, -30)
    P_near0 = g.scalar("NearFadeStartCm", 1200.0, -3400, 40)
    P_near1 = g.scalar("NearFadeEndCm", 5200.0, -3400, 110)
    P_depthfade = g.scalar("DepthFadeDistance", 1600.0, -3400, 180)
    P_nscale = g.scalar("NoiseScale", 0.00055, -3400, 250)
    P_nspeed = g.scalar("NoiseSpeed", 0.018, -3400, 320)
    P_nstrength = g.scalar("NoiseStrength", 0.74, -3400, 390)
    P_alpha = g.scalar("Alpha", 1.0, -3400, 460)
    P_bright = g.scalar("Brightness", 2.0, -3400, 530)
    P_maxop = g.scalar("MaxOpacity", 0.42, -3400, 600)
    P_minem = g.scalar("MinEmissive", 1.2, -3400, 670)
    P_color = g.vector("MistColor", (0.82, 0.84, 0.87), -3400, 760)

    uv_a = g.custom(-2900, 280, HLSL_UV_A, ["WorldPos", "NoiseScale", "NoiseSpeed", "Time"], "FLOAT2", "Fog UV A")
    g.link(wpos, ["", "XYZ", "XY"], uv_a, "WorldPos")
    g.link(P_nscale, "", uv_a, "NoiseScale")
    g.link(P_nspeed, "", uv_a, "NoiseSpeed")
    g.link(time, "", uv_a, "Time")

    uv_b = g.custom(-2900, 420, HLSL_UV_B, ["WorldPos", "NoiseScale", "NoiseSpeed", "Time"], "FLOAT2", "Fog UV B")
    g.link(wpos, ["", "XYZ", "XY"], uv_b, "WorldPos")
    g.link(P_nscale, "", uv_b, "NoiseScale")
    g.link(P_nspeed, "", uv_b, "NoiseSpeed")
    g.link(time, "", uv_b, "Time")

    s_a = g.expr("TextureSampleParameter2D", -2500, 240, parameter_name="FogNoise", texture=tex, sampler_type=ST.SAMPLERTYPE_LINEAR_COLOR)
    s_b = g.expr("TextureSampleParameter2D", -2500, 400, parameter_name="FogNoise", texture=tex, sampler_type=ST.SAMPLERTYPE_LINEAR_COLOR)
    g.link(uv_a, "", s_a, "UVs")
    g.link(uv_b, "", s_b, "UVs")

    c_rad = g.custom(-2000, -860, HLSL_RADIAL, ["VertexNormalWS", "CameraPos", "WorldPos", "SoftPower"], "FLOAT1", "Fog Soft Limb")
    g.link(wn, "", c_rad, "VertexNormalWS")
    g.link(cpos, "", c_rad, "CameraPos")
    g.link(wpos, ["", "XYZ"], c_rad, "WorldPos")
    g.link(P_soft, "", c_rad, "SoftPower")

    c_brk = g.custom(-2000, 300, HLSL_BREAKUP, ["nCloud", "nVert", "NoiseStrength"], "FLOAT1", "Fog Noise Breakup")
    g.link(s_a, ["R", "RGB", "RGBA"], c_brk, "nCloud")
    g.link(s_b, ["B", "G", "RGB", "RGBA"], c_brk, "nVert")
    g.link(P_nstrength, "", c_brk, "NoiseStrength")

    c_near = g.custom(-2000, -520, HLSL_NEAR, ["PixDepth", "Start", "End"], "FLOAT1", "Fog Near Camera Fade")
    g.link(pix, "", c_near, "PixDepth")
    g.link(P_near0, "", c_near, "Start")
    g.link(P_near1, "", c_near, "End")

    df = g.expr("DepthFade", -2000, -160, fade_distance_default=1600.0, opacity_default=1.0)
    try:
        g.link(P_depthfade, "", df, "FadeDistance")
    except Exception as exc:  # noqa: BLE001
        warn(f"DepthFade FadeDistance pin not linked ({exc}); using default")

    c_op = g.custom(-1300, -260, HLSL_OPACITY, ["Radial", "Breakup", "Density", "DF", "NearFade", "Alpha", "MaxOpacity"], "FLOAT1", "Fog Opacity")
    g.link(c_rad, "", c_op, "Radial")
    g.link(c_brk, "", c_op, "Breakup")
    g.link(P_density, "", c_op, "Density")
    g.link(df, "", c_op, "DF")
    g.link(c_near, "", c_op, "NearFade")
    g.link(P_alpha, "", c_op, "Alpha")
    g.link(P_maxop, "", c_op, "MaxOpacity")
    g.out(c_op, "", MP.MP_OPACITY)

    c_em = g.custom(-1300, 180, HLSL_EMISSIVE, ["Color", "Brightness", "Radial", "Breakup", "MinEmissive"], "FLOAT3", "Fog Emissive")
    g.link(P_color, ["RGB", "RGBA"], c_em, "Color")
    g.link(P_bright, "", c_em, "Brightness")
    g.link(c_rad, "", c_em, "Radial")
    g.link(c_brk, "", c_em, "Breakup")
    g.link(P_minem, "", c_em, "MinEmissive")
    g.out(c_em, "", MP.MP_EMISSIVE_COLOR)

    c_bc = g.custom(-1300, 420, "return max(Color * 0.75, float3(0.45, 0.45, 0.45));", ["Color"], "FLOAT3", "Fog BaseColor fallback")
    g.link(P_color, ["RGB", "RGBA"], c_bc, "Color")
    g.out(c_bc, "", MP.MP_BASE_COLOR)

    try:
        MEL.layout_material_expressions(mat)
    except Exception:  # noqa: BLE001
        pass
    compile_and_report(mat, FOG_MAT, do_compile, "M_MountainFog")
    return mat


# ===========================================================================
# 4b. M_MoonDisc (explicit lunar disc, Stage 5.5 follow-up)
# ===========================================================================
HLSL_MOON_LIMB = """// Lunar limb darkening: 1 at the centre of the disc, ~0.70 at the limb.
float3 N = normalize(VertexNormalWS + float3(0.0, 0.0, 0.0001));
float3 V = normalize(CameraPos - WorldPos + float3(0.0, 0.0, 0.0001));
float ndv = saturate(abs(dot(N, V)));
return 0.70 + 0.30 * pow(ndv, 0.6);"""

HLSL_MOON_EMISSIVE = """// Self-luminous lunar disc (Stage 5.5 follow-up): cool tint * brightness * limb darkening. Deliberately node-minimal
// (the textured variant rendered black at runtime); Unlit + no translucency fog so the disc 9 km away is never fogged.
return Tint * (Brightness * Limb);"""


def build_moon_material(tex, do_compile: bool):
    mat = create_or_load_material("M_MoonDisc", MOON_MAT, BM.BLEND_TRANSLUCENT, enum_get(SM_TYPE, "MSM_UNLIT") or SM_TYPE.MSM_DEFAULT_LIT, False, True)
    set_prop_safe(mat, "use_translucency_vertex_fog", False)
    set_prop_safe(mat, "allow_front_layer_translucency", False)
    set_prop_safe(mat, "cast_dynamic_shadow_as_masked", False)
    g = Graph(mat)
    wn = g.expr("VertexNormalWS", -2600, -320)
    wpos = g.expr("WorldPosition", -2600, -200)
    cpos = g.expr("CameraPositionWS", -2600, -80)
    P_br = g.scalar("MoonBrightness", 6.0, -2600, 20)
    P_tint = g.vector("MoonTint", (0.93, 0.96, 1.0), -2600, 100)
    P_op = g.scalar("MoonOpacity", 1.0, -2600, 190)
    c_limb = g.custom(-2100, -200, HLSL_MOON_LIMB, ["VertexNormalWS", "WorldPos", "CameraPos"], "FLOAT1", "Moon Limb Darkening")
    g.link(wn, "", c_limb, "VertexNormalWS")
    g.link(wpos, ["", "XYZ"], c_limb, "WorldPos")
    g.link(cpos, "", c_limb, "CameraPos")
    c_em = g.custom(-1200, -360, HLSL_MOON_EMISSIVE, ["Tint", "Brightness", "Limb"], "FLOAT3", "Moon Emissive")
    g.link(P_tint, ["RGB", "RGBA"], c_em, "Tint")
    g.link(P_br, "", c_em, "Brightness")
    g.link(c_limb, "", c_em, "Limb")
    g.out(c_em, "", MP.MP_EMISSIVE_COLOR)
    g.out(P_op, "", MP.MP_OPACITY)
    c_bc = g.custom(-1200, -120, "return float3(0.8, 0.8, 0.8);", [], "FLOAT3", "Moon BaseColor fallback")
    g.out(c_bc, "", MP.MP_BASE_COLOR)
    try:
        MEL.layout_material_expressions(mat)
    except Exception:  # noqa: BLE001
        pass
    compile_and_report(mat, MOON_MAT, do_compile, "M_MoonDisc")
    return mat


# ===========================================================================
# 5. Meshes
# ===========================================================================
def disable_nanite(mesh) -> bool:
    changed = False
    try:
        ns = mesh.get_editor_property("nanite_settings")
        if ns.get_editor_property("enabled"):
            ns.set_editor_property("enabled", False)
            mesh.set_editor_property("nanite_settings", ns)
            changed = True
    except Exception as exc:  # noqa: BLE001
        warn(f"nanite_settings update failed: {exc}")
    return changed


def import_mesh(file_name: str, dest_name: str, dest_path: str, mat):
    src = SRC_DIR / file_name
    if not src.is_file():
        raise RuntimeError(f"Missing {src}; run python Scripts/sky/gen_sky_assets.py")
    if EAL.does_asset_exist(dest_path):
        old = EAL.load_asset(dest_path)
        if isinstance(old, unreal.StaticMesh):
            try:
                old.set_material(0, mat)
            except Exception as exc:  # noqa: BLE001
                warn(f"mesh.set_material failed: {exc}")
            disable_nanite(old)
            save_asset(old, dest_path)
            REPORT["meshes"][dest_name] = {"path": dest_path, "reused": True, "material0": str(old.get_material(0).get_path_name()) if old.get_material(0) else None}
            log(f"Reused {dest_path} (material slot refreshed)")
            return old
    staging = f"{SKY_DIR}/_staging"
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", staging)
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
    objs = list(task.get_objects() or [])
    mesh = next((o for o in objs if isinstance(o, unreal.StaticMesh)), None)
    if mesh is None:
        raise RuntimeError(f"Interchange produced no StaticMesh for {src}")
    old_path = mesh.get_path_name().split(".")[0]
    if EAL.does_asset_exist(dest_path):
        if not EAL.delete_asset(dest_path):
            raise RuntimeError(f"Could not delete existing {dest_path}")
    if not EAL.rename_asset(old_path, dest_path):
        raise RuntimeError(f"rename_asset failed: {old_path} -> {dest_path}")
    try:
        if EAL.does_directory_exist(f"{staging}/{dest_name}"):
            EAL.delete_directory(f"{staging}/{dest_name}")
    except Exception as exc:  # noqa: BLE001
        warn(f"staging cleanup: {exc}")
    mesh = EAL.load_asset(dest_path)
    if not isinstance(mesh, unreal.StaticMesh):
        raise RuntimeError(f"Could not load imported mesh {dest_path}")
    try:
        mesh.set_material(0, mat)
    except Exception as exc:  # noqa: BLE001
        warn(f"mesh.set_material failed: {exc}")
    info = {"path": dest_path, "reused": False}
    try:
        disable_nanite(mesh)
        b = mesh.get_bounds()
        info["bounds_origin_cm"] = [round(b.origin.x, 2), round(b.origin.y, 2), round(b.origin.z, 2)]
        info["bounds_extent_cm"] = [round(b.box_extent.x, 2), round(b.box_extent.y, 2), round(b.box_extent.z, 2)]
        for attr_name, label in (("get_number_triangles", "tris"), ("get_num_triangles", "tris"), ("get_number_verts", "verts")):
            fn = getattr(unreal.EditorStaticMeshLibrary, attr_name, None)
            if fn is not None and label not in info:
                try:
                    info[label] = int(fn(mesh, 0))
                except Exception:  # noqa: BLE001
                    pass
        info["material0"] = str(mesh.get_material(0).get_path_name()) if mesh.get_material(0) else None
    except Exception as exc:  # noqa: BLE001
        warn(f"mesh stats failed: {exc}")
    save_asset(mesh, dest_path)
    REPORT["meshes"][dest_name] = info
    log(f"Imported {dest_path}: {info}")
    return mesh


# ===========================================================================
# 6. Cloud material instance (built-in volumetric cloud, tuned)
# ===========================================================================
def build_cloud_mi():
    parent = None
    try:
        parent = unreal.load_asset(ENGINE_CLOUD_PARENT)
    except Exception as exc:  # noqa: BLE001
        warn(f"load_asset({ENGINE_CLOUD_PARENT}) failed: {exc}")
    if parent is None:
        error(f"Engine volumetric cloud material instance missing: {ENGINE_CLOUD_PARENT}")
        return None
    mi = None
    try:
        if EAL.does_asset_exist(CLOUD_MI):
            mi = EAL.load_asset(CLOUD_MI)
    except Exception:  # noqa: BLE001
        mi = None
    if mi is None:
        mi = ASSET_TOOLS.create_asset("MI_ExoClouds", SKY_DIR, unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
        if mi is None:
            error(f"Could not create {CLOUD_MI}")
            return None
    try:
        mi.set_editor_property("parent", parent)
    except Exception as exc:  # noqa: BLE001
        warn(f"MI parent failed: {exc}")

    # Scalar overrides: cloud coverage / density / pattern scale.
    scalars = {
        "Cloud_GlobalCoverage": -0.36,    # ~30-45 % cumulus with blue sky between them (0.12 was a full overcast sheet)
        "Cloud_GlobalDensity": 0.0085,    # engine default 0.008
        "Layout_CloudGlobalScale": 256.0,
    }
    vectors = {
        "Cloud_AlbedoColor": (0.97, 0.97, 0.985, 0.55),
    }
    info = {"path": CLOUD_MI, "parent": str(parent.get_path_name()), "scalars": {}, "vectors": {}}
    for k, v in scalars.items():
        try:
            MEL.set_material_instance_scalar_parameter_value(mi, k, float(v))
            info["scalars"][k] = float(v)
        except Exception as exc:  # noqa: BLE001
            warn(f"MI scalar {k} failed: {exc}")
    for k, v in vectors.items():
        try:
            MEL.set_material_instance_vector_parameter_value(mi, k, unreal.LinearColor(float(v[0]), float(v[1]), float(v[2]), float(v[3])))
            info["vectors"][k] = list(v)
        except Exception as exc:  # noqa: BLE001
            warn(f"MI vector {k} failed: {exc}")
    try:
        MEL.update_material_instance(mi)
    except Exception:  # noqa: BLE001
        pass
    save_asset(mi, CLOUD_MI)
    REPORT["cloud_mi"] = info
    log(f"Built {CLOUD_MI}: {info}")
    return mi


def write_report() -> None:
    REPORT["errors"] = ERRORS
    data = json.dumps(REPORT, indent=2)
    for target in (SRC_DIR / "build_report.json", REPORT_MIRROR):
        try:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(data, encoding="utf-8")
        except Exception as exc:  # noqa: BLE001
            unreal.log_warning(f"[ExoSkyBuild] could not write {target}: {exc}")


def main() -> None:
    t0 = time.time()
    do_compile = "-AllowCommandletRendering" in unreal.SystemLibrary.get_command_line()
    if not do_compile:
        warn("Running without -AllowCommandletRendering: compile check skipped")
    EAL.make_directory(SKY_DIR)
    # Clean any stale staging leftovers from earlier attempts.
    try:
        if EAL.does_directory_exist(f"{SKY_DIR}/_staging"):
            EAL.delete_directory(f"{SKY_DIR}/_staging")
    except Exception:  # noqa: BLE001
        pass
    stars_tex = import_texture("T_SkyStars.png", "T_SkyStars", srgb=True, linear=False)
    noise_tex = import_texture("T_CloudNoise.png", "T_CloudNoise", srgb=False, linear=True)
    moon_tex = import_texture("T_MoonAlbedo.png", "T_MoonAlbedo", srgb=True, linear=False)
    stars_mat = build_star_material(stars_tex, do_compile=do_compile)
    fog_mat = build_fog_material(noise_tex, do_compile=do_compile)
    build_moon_material(moon_tex, do_compile=do_compile)
    import_mesh("SM_SkyDome.gltf", "SM_SkyDome", DOME_MESH, stars_mat)
    import_mesh("SM_FogPuff.gltf", "SM_FogPuff", PUFF_MESH, fog_mat)
    build_cloud_mi()
    REPORT["seconds"] = round(time.time() - t0, 2)
    write_report()
    log(f"Done in {REPORT['seconds']} s, errors={len(ERRORS)} warnings={len(WARNINGS)}")
    for e in ERRORS:
        unreal.log_error(f"[ExoSkyBuild] ERROR: {e}")


try:
    main()
except Exception:
    err = traceback.format_exc()
    ERRORS.append(err)
    unreal.log_error(f"[ExoSkyBuild] FATAL: {err}")
    write_report()
    raise
