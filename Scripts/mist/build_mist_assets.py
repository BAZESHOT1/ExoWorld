# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.2 (Agent FOG) - mist asset pipeline (idempotent, UE 5.9 editor Python).

Run:
    powershell -ExecutionPolicy Bypass -File Scripts\vegetation\run_ue_python.ps1 -Script Scripts\mist\build_mist_assets.py -LogName build_mist

Prerequisite: SourceArt/Mist/T_MistNoise.png + SM_MistPuff.gltf from Scripts/mist/gen_mist_assets.py.

Builds:
  /Game/Water/Mist/T_MistNoise    512 linear RGBA tiling cloud noise (R low cloud, G mid detail, B vertical wisps, A broad)
  /Game/Water/Mist/M_MistSoft     Stage 5.3 Unlit + Translucent + TwoSided soft LAKE mist material:
                                  radial limb softness from |dot(N, V)|, world-aligned noise breakup, DepthFade against
                                  opaque geometry, near-camera fade (no clipping when inside), per-MID Alpha/Density,
                                  neutral light-grey MistColor (0.79,0.81,0.83) * Brightness 2.0 with a hard MinEmissive
                                  floor (1.25 linear, never black) and a hard MaxOpacity cap (0.40, never opaque smoke).
  /Game/Water/Mist/SM_MistPuff    1 m UV ellipsoid (radius 50 cm, origin centred), material slot -> M_MistSoft.
  SourceArt/Mist/build_report.json + Saved/mist_tools/build_report.json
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
SRC_DIR = ROOT / "SourceArt" / "Mist"
REPORT_MIRROR = ROOT / "Saved" / "mist_tools" / "build_report.json"
MIST_DIR = "/Game/Water/Mist"
TEX_PATH = f"{MIST_DIR}/T_MistNoise"
MAT_NAME = "M_MistSoft"
MAT_PATH = f"{MIST_DIR}/{MAT_NAME}"
MESH_NAME = "SM_MistPuff"
MESH_PATH = f"{MIST_DIR}/{MESH_NAME}"

ERRORS: list[str] = []
WARNINGS: list[str] = []
REPORT: dict = {"textures": [], "material": {}, "mesh": {}, "warnings": []}


def log(msg: str) -> None:
    unreal.log(f"[ExoMist] {msg}")


def warn(msg: str) -> None:
    WARNINGS.append(msg)
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoMist] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    unreal.log_error(f"[ExoMist] {msg}")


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


# ===========================================================================
# 1. Texture
# ===========================================================================
def import_noise_texture():
    EAL.make_directory(MIST_DIR)
    src = SRC_DIR / "T_MistNoise.png"
    if not src.is_file():
        raise RuntimeError(f"Missing {src}; run python Scripts/mist/gen_mist_assets.py")
    manifest_path = SRC_DIR / ".import_manifest.json"
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except Exception:  # noqa: BLE001
        manifest = {}
    digest = hashlib.md5(src.read_bytes()).hexdigest()
    existing = None
    try:
        if EAL.does_asset_exist(TEX_PATH):
            existing = EAL.load_asset(TEX_PATH)
    except Exception:  # noqa: BLE001
        existing = None
    if isinstance(existing, unreal.Texture2D) and manifest.get("T_MistNoise") == digest:
        tex = existing
        REPORT["textures"].append({"path": TEX_PATH, "reused": True, "size": [int(tex.blueprint_get_size_x()), int(tex.blueprint_get_size_y())]})
        log(f"Reused {TEX_PATH} (unchanged source)")
        return tex
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", MIST_DIR)
    task.set_editor_property("destination_name", "T_MistNoise")
    task.set_editor_property("automated", True)
    task.set_editor_property("replace_existing", True)
    task.set_editor_property("replace_existing_settings", True)
    task.set_editor_property("save", False)
    try:
        task.set_editor_property("async_", False)
    except Exception:
        pass
    ASSET_TOOLS.import_asset_tasks([task])
    tex = EAL.load_asset(TEX_PATH)
    if not isinstance(tex, unreal.Texture2D):
        raise RuntimeError(f"Texture import failed: {TEX_PATH}")
    tex.set_editor_property("srgb", False)
    tex.set_editor_property("never_stream", True)
    tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
    tex.set_editor_property("flip_green_channel", False)
    tex.set_editor_property("compression_no_alpha", False)
    lg = enum_get(unreal.TextureGroup, "TEXTUREGROUP_WORLD")
    if lg is not None:
        tex.set_editor_property("lod_group", lg)
    if not save_asset(tex, TEX_PATH):
        raise RuntimeError(f"Could not save {TEX_PATH}")
    manifest["T_MistNoise"] = digest
    try:
        manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    except Exception:  # noqa: BLE001
        pass
    size = [int(tex.blueprint_get_size_x()), int(tex.blueprint_get_size_y())]
    REPORT["textures"].append({"path": TEX_PATH, "reused": False, "size": size})
    log(f"Imported {TEX_PATH} ({size[0]}x{size[1]})")
    return tex


# ===========================================================================
# 2. Material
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
            except Exception:
                pass
        return node

    def link(self, src, outputs, dst, input_name: str):
        outs = [outputs] if isinstance(outputs, str) else list(outputs)
        for o in outs:
            try:
                if MEL.connect_material_expressions(src, o, dst, input_name):
                    return o
            except Exception:
                continue
        raise RuntimeError(f"connect_material_expressions failed: {src.get_name()} {outs} -> {dst.get_name()}[{input_name!r}]")

    def out(self, src, outputs, prop):
        outs = [outputs] if isinstance(outputs, str) else list(outputs)
        for o in outs:
            try:
                if MEL.connect_material_property(src, o, prop):
                    return o
            except Exception:
                continue
        raise RuntimeError(f"connect_material_property failed: {src.get_name()} {outs} -> {prop}")

    def scalar(self, name: str, default: float, x: int, y: int):
        return self.expr("ScalarParameter", x, y, parameter_name=name, default_value=float(default))

    def vector(self, name: str, rgb, x: int, y: int):
        return self.expr("VectorParameter", x, y, parameter_name=name,
                         default_value=unreal.LinearColor(float(rgb[0]), float(rgb[1]), float(rgb[2]), 1.0))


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

HLSL_BREAKUP = """// Stage 5.3: soft wispy density variation (two world-space noise layers, vertical slice weighted higher so low
// grazing views over a lake show soft wisps instead of horizontal bands). Low contrast (0.42..1.10) so the mist
// stays an even, soft veil. NoiseStrength = 0 -> 1.0.
float c = saturate(nCloud * 0.45 + nVert * 0.55);
float b = 0.42 + 0.68 * smoothstep(0.20, 0.86, c);
return lerp(1.0, b, saturate(NoiseStrength));"""

HLSL_NEAR = """// Near-camera fade: the surface fades out as it gets within a few tens of cm of the lens, so walking into / through
// a puff never clips or pops.
float t = saturate((PixDepth - Start) / max(End - Start, 1.0));
return t * t * (3.0 - 2.0 * t);"""

HLSL_OPACITY = """// Stage 5.3: opacity = soft limb * noise breakup * density * depth fade * near-camera fade * fade alpha, with a
// HARD upper cap (MaxOpacity ~0.40) so stacked sub-puffs can never become an opaque grey/black smoke blob.
return min(saturate(Radial * Breakup * Density * DF * NearFade * Alpha), MaxOpacity);"""

HLSL_EMISSIVE = """// Stage 5.3: neutral LIGHT-GREY unlit emissive. The Stage 5.2 formula emitted only ~0.5-1.0 linear grey, which
// against the bright HDR sky / sunlit water was darker than the scene behind it and read as dark "black smoke".
// Now: MistColor ~0.80 * Brightness ~2.0 * mild modulation, with a hard MinEmissive floor (>= 1.25 linear) that
// no noise / limb value can push down. The result is always a light grey, lighter over dark forest and still
// light grey (never black) over bright water and sky.
float3 col = Color * (Brightness * (0.92 + 0.10 * Breakup) * (0.92 + 0.08 * Radial));
return max(col, float3(MinEmissive, MinEmissive, MinEmissive));"""


def build_material(tex, do_compile: bool):
    mat = None
    try:
        if EAL.does_asset_exist(MAT_PATH):
            mat = EAL.load_asset(MAT_PATH)
    except Exception:  # noqa: BLE001
        mat = None
    if mat is not None and not isinstance(mat, unreal.Material):
        raise RuntimeError(f"{MAT_PATH} exists but is not a Material")
    if mat is None:
        EAL.make_directory(MIST_DIR)
        mat = ASSET_TOOLS.create_asset(MAT_NAME, MIST_DIR, unreal.Material, unreal.MaterialFactoryNew())
        if mat is None:
            raise RuntimeError(f"Could not create {MAT_PATH}")
    MEL.delete_all_material_expressions(mat)

    mat.set_editor_property("blend_mode", BM.BLEND_TRANSLUCENT)
    unlit = enum_get(SM_TYPE, "MSM_UNLIT")
    if unlit is None:
        warn("MSM_UNLIT enum not found; using DefaultLit fallback")
        mat.set_editor_property("shading_model", SM_TYPE.MSM_DEFAULT_LIT)
    else:
        mat.set_editor_property("shading_model", unlit)
    mat.set_editor_property("two_sided", True)
    mat.set_editor_property("used_with_static_mesh", True)
    mat.set_editor_property("used_with_instanced_static_meshes", True)
    tlm = enum_get(unreal.TranslucencyLightingMode, "TLM_VOLUMETRIC_NON_DIRECTIONAL", "TLM_SURFACE")
    if tlm is not None:
        try:
            mat.set_editor_property("translucency_lighting_mode", tlm)
        except Exception:
            pass
    for prop, val in (("cast_dynamic_shadow_as_masked", False), ("allow_front_layer_translucency", True),
                      ("dithered_lod_transition", False), ("use_translucency_vertex_fog", True)):
        try:
            mat.set_editor_property(prop, val)
        except Exception:
            pass

    g = Graph(mat)
    # Inputs
    wn = g.expr("VertexNormalWS", -3400, -900)
    wpos = g.expr("WorldPosition", -3400, -780)
    cpos = g.expr("CameraPositionWS", -3400, -660)
    time = g.expr("Time", -3400, -540)
    pix = g.expr("PixelDepth", -3400, -420)
    scene_depth = g.expr("SceneDepth", -3400, -300)

    # Parameters (Stage 5.3 soft light-grey defaults; C++ MIDs overwrite MistColor/Brightness/MaxOpacity/Alpha/Density)
    P_density = g.scalar("Density", 0.56, -3400, -100)
    P_soft = g.scalar("SoftPower", 2.2, -3400, -30)
    P_near0 = g.scalar("NearFadeStartCm", 40.0, -3400, 40)
    P_near1 = g.scalar("NearFadeEndCm", 260.0, -3400, 110)
    P_depthfade = g.scalar("DepthFadeDistance", 140.0, -3400, 180)
    P_nscale = g.scalar("NoiseScale", 0.0016, -3400, 250)
    P_nspeed = g.scalar("NoiseSpeed", 0.025, -3400, 320)
    P_nstrength = g.scalar("NoiseStrength", 0.62, -3400, 390)
    P_alpha = g.scalar("Alpha", 1.0, -3400, 460)
    P_bright = g.scalar("Brightness", 2.0, -3400, 530)
    P_maxop = g.scalar("MaxOpacity", 0.40, -3400, 600)
    P_minem = g.scalar("MinEmissive", 1.25, -3400, 670)
    P_color = g.vector("MistColor", (0.79, 0.81, 0.83), -3400, 760)

    # UVs
    uv_a = g.custom(-2900, 280, HLSL_UV_A, ["WorldPos", "NoiseScale", "NoiseSpeed", "Time"], "FLOAT2", "Mist UV A")
    g.link(wpos, ["", "XYZ", "XY"], uv_a, "WorldPos")
    g.link(P_nscale, "", uv_a, "NoiseScale")
    g.link(P_nspeed, "", uv_a, "NoiseSpeed")
    g.link(time, "", uv_a, "Time")

    uv_b = g.custom(-2900, 420, HLSL_UV_B, ["WorldPos", "NoiseScale", "NoiseSpeed", "Time"], "FLOAT2", "Mist UV B")
    g.link(wpos, ["", "XYZ", "XY"], uv_b, "WorldPos")
    g.link(P_nscale, "", uv_b, "NoiseScale")
    g.link(P_nspeed, "", uv_b, "NoiseSpeed")
    g.link(time, "", uv_b, "Time")

    # Noise samples (two UV layers; same texture, linear sampler)
    s_a = g.expr("TextureSampleParameter2D", -2500, 240, parameter_name="MistNoise", texture=tex, sampler_type=ST.SAMPLERTYPE_LINEAR_COLOR)
    s_b = g.expr("TextureSampleParameter2D", -2500, 400, parameter_name="MistNoise", texture=tex, sampler_type=ST.SAMPLERTYPE_LINEAR_COLOR)
    g.link(uv_a, "", s_a, "UVs")
    g.link(uv_b, "", s_b, "UVs")

    # Radial limb
    c_rad = g.custom(-2000, -860, HLSL_RADIAL, ["VertexNormalWS", "CameraPos", "WorldPos", "SoftPower"], "FLOAT1", "Mist Soft Limb")
    g.link(wn, "", c_rad, "VertexNormalWS")
    g.link(cpos, "", c_rad, "CameraPos")
    g.link(wpos, ["", "XYZ"], c_rad, "WorldPos")
    g.link(P_soft, "", c_rad, "SoftPower")

    # Noise breakup
    c_brk = g.custom(-2000, 300, HLSL_BREAKUP, ["nCloud", "nVert", "NoiseStrength"], "FLOAT1", "Mist Noise Breakup")
    g.link(s_a, ["R", "RGB", "RGBA"], c_brk, "nCloud")
    g.link(s_b, ["B", "G", "RGB", "RGBA"], c_brk, "nVert")
    g.link(P_nstrength, "", c_brk, "NoiseStrength")

    # Near-camera fade
    c_near = g.custom(-2000, -520, HLSL_NEAR, ["PixDepth", "Start", "End"], "FLOAT1", "Mist Near Camera Fade")
    g.link(pix, "", c_near, "PixDepth")
    g.link(P_near0, "", c_near, "Start")
    g.link(P_near1, "", c_near, "End")

    # Depth fade against opaque geometry (terrain, trees, rocks, banks). Water is translucent and does not write
    # depth, so the mist is NOT faded away by the water surface itself - it stays visible over lakes and rivers.
    df = g.expr("DepthFade", -2000, -160, fade_distance_default=140.0, opacity_default=1.0)
    try:
        g.link(P_depthfade, "", df, "FadeDistance")
    except Exception as exc:  # noqa: BLE001
        warn(f"DepthFade FadeDistance pin not linked ({exc}); using default")

    # Opacity (hard MaxOpacity cap)
    c_op = g.custom(-1300, -260, HLSL_OPACITY, ["Radial", "Breakup", "Density", "DF", "NearFade", "Alpha", "MaxOpacity"], "FLOAT1", "Mist Opacity")
    g.link(c_rad, "", c_op, "Radial")
    g.link(c_brk, "", c_op, "Breakup")
    g.link(P_density, "", c_op, "Density")
    g.link(df, "", c_op, "DF")
    g.link(c_near, "", c_op, "NearFade")
    g.link(P_alpha, "", c_op, "Alpha")
    g.link(P_maxop, "", c_op, "MaxOpacity")
    g.out(c_op, "", MP.MP_OPACITY)

    # Emissive (unlit surface colour, light-grey floor)
    c_em = g.custom(-1300, 180, HLSL_EMISSIVE, ["Color", "Brightness", "Radial", "Breakup", "MinEmissive"], "FLOAT3", "Mist Emissive")
    g.link(P_color, ["RGB", "RGBA"], c_em, "Color")
    g.link(P_bright, "", c_em, "Brightness")
    g.link(c_rad, "", c_em, "Radial")
    g.link(c_brk, "", c_em, "Breakup")
    g.link(P_minem, "", c_em, "MinEmissive")
    g.out(c_em, "", MP.MP_EMISSIVE_COLOR)

    # Base colour fallback (lit shading fallback, unlit ignores it)
    c_bc = g.custom(-1300, 420, "return max(Color * 0.75, float3(0.5, 0.5, 0.5));", ["Color"], "FLOAT3", "Mist BaseColor fallback")
    g.link(P_color, ["RGB", "RGBA"], c_bc, "Color")
    g.out(c_bc, "", MP.MP_BASE_COLOR)

    try:
        MEL.layout_material_expressions(mat)
    except Exception as exc:  # noqa: BLE001
        warn(f"layout skipped: {exc}")

    save_asset(mat, MAT_PATH)
    REPORT["material"] = {"path": MAT_PATH, "shading_model": str(prop_safe(mat, "shading_model")),
                          "blend_mode": str(prop_safe(mat, "blend_mode")), "two_sided": bool(prop_safe(mat, "two_sided")),
                          "domain": str(prop_safe(mat, "material_domain")),
                          "stage": "5.3 light-grey soft lake mist (MinEmissive floor, MaxOpacity cap)"}
    try:
        params = {}
        for n in ("Density", "Brightness", "MaxOpacity", "MinEmissive", "Alpha", "SoftPower", "NearFadeStartCm",
                  "NearFadeEndCm", "DepthFadeDistance", "NoiseStrength"):
            params[n] = float(MEL.get_material_default_scalar_parameter_value(mat, n))
        col = MEL.get_material_default_vector_parameter_value(mat, "MistColor")
        params["MistColor"] = [round(float(col.r), 3), round(float(col.g), 3), round(float(col.b), 3)]
        REPORT["material"]["parameters"] = params
    except Exception as exc:  # noqa: BLE001
        warn(f"parameter snapshot failed: {exc}")
    if do_compile:
        try:
            MEL.recompile_material(mat)
            errs = [str(e) for e in (MEL.get_material_error_expressions(mat) or [])]
            REPORT["material"]["compile_errors"] = errs
            if errs:
                error(f"{MAT_PATH} compile errors ({len(errs)}): {errs[:6]}")
            else:
                st = MEL.get_statistics(mat)
                stats = {
                    "vertex_instructions": int(getattr(st, "num_vertex_shader_instructions", -1)),
                    "pixel_instructions": int(getattr(st, "num_pixel_shader_instructions", -1)),
                    "samplers": int(getattr(st, "num_samplers", -1)),
                    "pixel_texture_samples": int(getattr(st, "num_pixel_texture_samples", -1)),
                }
                REPORT["material"]["stats"] = stats
                log(f"[compile] {MAT_PATH}: OK errors=0 stats={stats}")
        except Exception as exc:  # noqa: BLE001
            error(f"{MAT_PATH} compile check failed: {exc}")
        save_asset(mat, MAT_PATH)
    return mat


def prop_safe(obj, name):
    try:
        return obj.get_editor_property(name)
    except Exception:
        return None


# ===========================================================================
# 3. Mesh
# ===========================================================================
def disable_nanite(mesh) -> bool:
    """A translucent material cannot be used on a Nanite mesh (Invalid material warning, nothing renders).
    SM_MistPuff is a 672-triangle sphere, so plain static-mesh rendering is the right path."""
    changed = False
    try:
        ns = mesh.get_editor_property("nanite_settings")
        if ns.get_editor_property("enabled"):
            ns.set_editor_property("enabled", False)
            mesh.set_editor_property("nanite_settings", ns)
            changed = True
        REPORT["mesh"]["nanite_enabled"] = bool(ns.get_editor_property("enabled"))
    except Exception as exc:  # noqa: BLE001
        warn(f"nanite_settings update failed: {exc}")
    return changed


def import_mesh(mat):
    src = SRC_DIR / "SM_MistPuff.gltf"
    if not src.is_file():
        raise RuntimeError(f"Missing {src}; run python Scripts/mist/gen_mist_assets.py")
    staging = f"{MIST_DIR}/_staging"
    if EAL.does_asset_exist(MESH_PATH):
        old = EAL.load_asset(MESH_PATH)
        if isinstance(old, unreal.StaticMesh) and old.get_material(0) == mat:
            REPORT["mesh"] = {"path": MESH_PATH, "reused": True}
            if disable_nanite(old):
                save_asset(old, MESH_PATH)
                REPORT["mesh"]["nanite_fixed"] = True
                log(f"Reused {MESH_PATH} and disabled Nanite (translucent material requires non-Nanite mesh)")
            else:
                log(f"Reused existing {MESH_PATH}")
            return old
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", staging)
    task.set_editor_property("destination_name", MESH_NAME)
    task.set_editor_property("automated", True)
    task.set_editor_property("replace_existing", True)
    task.set_editor_property("replace_existing_settings", True)
    task.set_editor_property("save", False)
    try:
        task.set_editor_property("async_", False)
    except Exception:
        pass
    ASSET_TOOLS.import_asset_tasks([task])
    objs = list(task.get_objects() or [])
    mesh = next((o for o in objs if isinstance(o, unreal.StaticMesh)), None)
    if mesh is None:
        raise RuntimeError(f"Interchange produced no StaticMesh for {src}")
    old_path = mesh.get_path_name().split(".")[0]
    if EAL.does_asset_exist(MESH_PATH):
        if not EAL.delete_asset(MESH_PATH):
            raise RuntimeError(f"Could not delete existing {MESH_PATH}")
    if not EAL.rename_asset(old_path, MESH_PATH):
        raise RuntimeError(f"rename_asset failed: {old_path} -> {MESH_PATH}")
    try:
        if EAL.does_directory_exist(f"{staging}/{MESH_NAME}"):
            EAL.delete_directory(f"{staging}/{MESH_NAME}")
    except Exception as exc:  # noqa: BLE001
        warn(f"staging cleanup: {exc}")
    mesh = EAL.load_asset(MESH_PATH)
    if not isinstance(mesh, unreal.StaticMesh):
        raise RuntimeError(f"Could not load imported mesh {MESH_PATH}")
    try:
        mesh.set_material(0, mat)
    except Exception as exc:  # noqa: BLE001
        warn(f"mesh.set_material failed: {exc}")
    if not save_asset(mesh, MESH_PATH):
        raise RuntimeError(f"Could not save {MESH_PATH}")
    info = {"path": MESH_PATH, "reused": False}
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
                except Exception:
                    pass
        info["material0"] = str(mesh.get_material(0).get_path_name()) if mesh.get_material(0) else None
    except Exception as exc:  # noqa: BLE001
        warn(f"mesh stats failed: {exc}")
    REPORT["mesh"] = info
    log(f"Imported {MESH_PATH}: {info}")
    return mesh


def write_report() -> None:
    REPORT["errors"] = ERRORS
    data = json.dumps(REPORT, indent=2)
    for target in (SRC_DIR / "build_report.json", REPORT_MIRROR):
        try:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(data, encoding="utf-8")
        except Exception as exc:  # noqa: BLE001
            unreal.log_warning(f"[ExoMist] could not write {target}: {exc}")


def main() -> None:
    t0 = time.time()
    do_compile = "-AllowCommandletRendering" in unreal.SystemLibrary.get_command_line()
    if not do_compile:
        warn("Running without -AllowCommandletRendering: compile check skipped")
    tex = import_noise_texture()
    mat = build_material(tex, do_compile=do_compile)
    import_mesh(mat)
    REPORT["seconds"] = round(time.time() - t0, 2)
    write_report()
    log(f"Done in {REPORT['seconds']} s, errors={len(ERRORS)} warnings={len(WARNINGS)}")
    for e in ERRORS:
        unreal.log_error(f"[ExoMist] ERROR: {e}")


try:
    main()
except Exception:
    err = traceback.format_exc()
    ERRORS.append(err)
    unreal.log_error(f"[ExoMist] FATAL: {err}")
    write_report()
    raise
