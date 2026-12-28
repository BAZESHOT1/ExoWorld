# -*- coding: utf-8 -*-
"""ExoWorld Stage 2 - vegetation asset pipeline (idempotent, Unreal Engine 5.9 editor Python).

Run headless:
  UnrealEditor-Cmd.exe ExoWorld.uproject -run=pythonscript
      -script=Scripts/vegetation/import_vegetation_assets.py
      -unattended -nop4 -nosplash -stdout -AllowCommandletRendering

What it builds / imports
------------------------
1.  /Game/Vegetation/MPC_ExoWind                     material parameter collection (7 params, exact names)
2.  /Game/Textures/Vegetation/...                    Poly Haven + ambientCG 1k bark/leaf/grass textures
                                                     (+ 6 bark/wood displacement height maps), composed
                                                     leaf-card atlas tiles, utility textures
3.  /Game/Materials/Vegetation/M_ExoTreeBark         opaque bark master (UV tiling, detail normal, height
                                                     cavity/relief, per-instance variation, slow small wind lean WPO)
    /Game/Materials/Vegetation/M_ExoTreeFoliage      masked two-sided TWO-SIDED FOLIAGE master (subsurface
                                                     transmission, instance hue/value variation, slow crown sway +
                                                     gentle flutter WPO, near-only camera fade, UsedWithNanite)
    /Game/Materials/Vegetation/M_ExoGrass            masked two-sided TWO-SIDED FOLIAGE grass master
                                                     (subsurface transmission, per-blade/instance variation,
                                                     root-to-tip gradient, rolling-wave bend + soft flutter + player
                                                     push WPO, near-only camera fade)
    WPO contract: read MPC_ExoWind only (WindDir, WindStrength, Gust, WindTime, PlayerPush*); slow natural
    motion (~0.09-0.15 Hz sway, < 1 Hz flutter); camera-distance fade (WindFadeStartCm/WindFadeEndCm,
    SwayFrequencyScale) so only near grass and near tree foliage animate. See WIND_ANIMATION.md section 9.
4.  Material instances:
      MI_Bark_<species>, MI_Bark_shrub, MI_CutWood, MI_VegetationDebris
      MI_Foliage_<species>, MI_Foliage_shrub_*[_1]
      MI_Grass_grass_meadow, MI_Grass_grass_tall, MI_Grass_grass_dry
5.  /Game/Meshes/Vegetation/SM_*                     40 static meshes (Interchange glTF/GLB import):
      trees   : Agent I procedural glTFs (Generated/SM_Tree_<key>_<0|1>.gltf + _lod.gltf)
      shrubs  : Poly Haven prepared GLBs (Prepared/SM_Shrub_*.glb)
      grass   : Agent I procedural grass clumps (Generated/SM_Grass_<key>_<0|1>.gltf + _lod.gltf)
      axe     : Agent I SM_Axe.gltf
    Nanite enabled on the imported broadleaf trees (birch/oak/beech detailed + lod), disabled on the
    conifer fallbacks, shrubs, grass and axe; collision stripped, material slots remapped to the wind-enabled MIs.
6.  /Game/Audio/Vegetation/S_*.wav                   15 synthesized SoundWave assets
7.  Content/Vegetation/render_manifest.json          schema v1 consumed by FExoVegetationRenderLibrary.
    Hybrid Stage 2.5 mapping: Frostscape native meshes (/Game/Frostscape/Meshes/SM_Hemlock_*,
    SM_Fern_*, SM_Bush_*, read-only, with optional uniform "scale" normalising the source mesh to the
    species nominal height) for conifers + shrubs; Agent I Generated broadleaf trees (birch/oak/beech)
    with our materials and our imported procedural grass clumps (M_ExoGrass, slow wind, near-only fade)
    for grass. Frostscape-native components get WPO disabled at runtime (pack Pivot Painter wind twitches
    too fast); missing Frostscape assets fall back to the imported procedural meshes per species.
8.  SourceArt/Vegetation/import_report.json          build report (bounds, slots, counts, compile stats)

Prerequisites:
  python Scripts/vegetation/fetch_vegetation_assets.py
  python Scripts/vegetation/prepare_polyhaven_models.py
  python Scripts/vegetation/synthesize_vegetation_audio.py
  python Scripts/vegetation/gen_vegetation_meshes.py      (Agent I, procedural fallback glTFs)
"""
from __future__ import annotations

import json
import time
import traceback
from pathlib import Path

import unreal

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
ASSET_TOOLS = unreal.AssetToolsHelpers.get_asset_tools()
ESL = unreal.EditorStaticMeshLibrary
MP = unreal.MaterialProperty
BM = unreal.BlendMode
SM_TYPE = unreal.MaterialShadingModel
ST = unreal.MaterialSamplerType
MP_SUBSURFACE_COLOR = getattr(MP, "MP_SUBSURFACE_COLOR", None)  # Subsurface Color pin (Two-Sided Foliage transmission)

MESH_DIR = "/Game/Meshes/Vegetation"
MAT_DIR = "/Game/Materials/Vegetation"
TEX_DIR = "/Game/Textures/Vegetation"
VEG_DIR = "/Game/Vegetation"
AUDIO_DIR = "/Game/Audio/Vegetation"
MPC_NAME = "MPC_ExoWind"
MPC_PATH = f"{VEG_DIR}/{MPC_NAME}"

PH_TEX_DIR = f"{TEX_DIR}/PH"
ACG_TEX_DIR = f"{TEX_DIR}/ACG"
LEAF_TEX_DIR = f"{TEX_DIR}/Leaves"
FS_TEX_DIR = f"{TEX_DIR}/Frostscape"
COMMON_TEX_DIR = f"{TEX_DIR}/common"
# Derived Frostscape textures (made from the read-only pack textures by Scripts/vegetation/make_frostscape_derived_textures.py)
# imported into /Game/Textures/Vegetation/Frostscape so our calm-wind MIs can use them on the hemlock/fern/bush meshes.
FS_DERIVED_TEXTURES = [
    ("T_FS_HemlockLeaves_D", "BC_ALPHA"), ("T_FS_HemlockLeaves_N", "N_DX"), ("T_FS_HemlockLeaves_ARM", "DATA"),
    ("T_FS_HemlockBark_D", "BC"), ("T_FS_HemlockBark_N", "N_DX"), ("T_FS_HemlockBark_ARM", "DATA"),
    ("T_FS_HemlockBark_H", "DATA"),
    ("T_FS_VegAtlas_D", "BC_ALPHA"), ("T_FS_VegAtlas_N", "N_DX"), ("T_FS_VegAtlas_ARM", "DATA"),
]

ERRORS: list[str] = []
REPORT: dict = {"textures": [], "materials": {}, "instances": {}, "meshes": {}, "sounds": [], "warnings": []}


def log(msg: str) -> None:
    unreal.log(f"[ExoVeg] {msg}")


def warn(msg: str) -> None:
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoVeg] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    unreal.log_error(f"[ExoVeg] {msg}")


def asset_exists(path: str) -> bool:
    try:
        return bool(EAL.does_asset_exist(path))
    except Exception:
        return False


def load_asset(path: str, cls=None):
    obj = None
    try:
        obj = EAL.load_asset(path)
    except Exception:
        obj = None
    if obj is None:
        raise RuntimeError(f"Asset not found: {path}")
    if cls is not None and not isinstance(obj, cls):
        raise RuntimeError(f"Asset {path} is {type(obj).__name__}, expected {cls.__name__}")
    return obj


def load_optional(path: str):
    try:
        return EAL.load_asset(path) if asset_exists(path) else None
    except Exception:
        return None


def texture_param_name(asset) -> str:
    """Returns the first texture parameter name of a material instance (for logging/verification)."""
    return ""


# ===========================================================================
# 1. Material parameter collection
# ===========================================================================

MPC_VECTORS = [
    ("WindDir", (1.0, 0.0, 0.0, 0.0)),
    ("PlayerPos", (0.0, 0.0, 0.0, 0.0)),
]
MPC_SCALARS = [
    ("WindStrength", 0.35),
    ("Gust", 0.2),
    ("WindTime", 0.0),
    ("PlayerPushRadius", 190.0),
    ("PlayerPushStrength", 0.85),
]


def ensure_mpc():
    EAL.make_directory(VEG_DIR)
    mpc = load_optional(MPC_PATH)
    if mpc is not None and not isinstance(mpc, unreal.MaterialParameterCollection):
        error(f"{MPC_PATH} exists but is not a MaterialParameterCollection")
        return None
    if mpc is None:
        mpc = ASSET_TOOLS.create_asset(MPC_NAME, VEG_DIR, unreal.MaterialParameterCollection,
                                       unreal.MaterialParameterCollectionFactoryNew())
        if mpc is None:
            raise RuntimeError(f"Could not create {MPC_PATH}")
    else:
        # Skip the save (and its file rewrite) when the existing collection already matches the contract.
        try:
            cur_s = {str(p.get_editor_property("parameter_name")): float(p.get_editor_property("default_value"))
                     for p in (mpc.get_editor_property("scalar_parameters") or [])}
            cur_v = {str(p.get_editor_property("parameter_name")): p.get_editor_property("default_value")
                     for p in (mpc.get_editor_property("vector_parameters") or [])}
            ok = set(cur_s) == {n for n, _ in MPC_SCALARS} and set(cur_v) == {n for n, _ in MPC_VECTORS}
            ok = ok and all(abs(cur_s[n] - d) < 1e-5 for n, d in MPC_SCALARS)
            ok = ok and all(abs(cur_v[n].r - v[0]) < 1e-5 and abs(cur_v[n].g - v[1]) < 1e-5 and abs(cur_v[n].b - v[2]) < 1e-5 for n, v in MPC_VECTORS)
            if ok:
                log(f"MPC {MPC_PATH}: already up to date (not rewritten)")
                return mpc
        except Exception:
            pass
    scalars = []
    for name, default in MPC_SCALARS:
        p = unreal.CollectionScalarParameter()
        p.set_editor_property("parameter_name", name)
        p.set_editor_property("default_value", float(default))
        scalars.append(p)
    vectors = []
    for name, (r, g, b, a) in MPC_VECTORS:
        p = unreal.CollectionVectorParameter()
        p.set_editor_property("parameter_name", name)
        p.set_editor_property("default_value", unreal.LinearColor(r, g, b, a))
        vectors.append(p)
    mpc.set_editor_property("scalar_parameters", scalars)
    mpc.set_editor_property("vector_parameters", vectors)
    if not EAL.save_loaded_asset(mpc, False):
        raise RuntimeError(f"Failed to save {MPC_PATH}")
    # Read back for the report.
    try:
        s_names = [str(n) for n in (mpc.get_editor_property("scalar_parameters") or [])]
    except Exception:
        s_names = []
    log(f"MPC {MPC_PATH}: vectors={[n for n, _ in MPC_VECTORS]} scalars={[n for n, _ in MPC_SCALARS]}")
    return mpc


# ===========================================================================
# 2. Textures
# ===========================================================================

def configure_texture(tex, kind: str) -> None:
    """kind: BC (sRGB, no alpha), BC_ALPHA (sRGB, keep alpha), N_DX / N_GL (normal map; GL flipped to DX),
    DATA (linear data, ARM / masks)."""
    if kind in ("BC", "BC_ALPHA"):
        tex.set_editor_property("srgb", True)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
        tex.set_editor_property("flip_green_channel", False)
        tex.set_editor_property("compression_no_alpha", kind == "BC")
    elif kind in ("N_DX", "N_GL"):
        tex.set_editor_property("srgb", False)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_NORMALMAP)
        # Poly Haven *_nor_gl maps are OpenGL (green up); UE expects DirectX (green down) -> flip G.
        tex.set_editor_property("flip_green_channel", kind == "N_GL")
        tex.set_editor_property("compression_no_alpha", True)
    else:
        tex.set_editor_property("srgb", False)
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
        tex.set_editor_property("flip_green_channel", False)
        tex.set_editor_property("compression_no_alpha", True)


def import_texture(src: Path, dest_dir: str, dest_name: str, kind: str):
    if not src.is_file():
        raise RuntimeError(f"Source texture missing: {src}")
    EAL.make_directory(dest_dir)
    asset_path = f"{dest_dir}/{dest_name}"
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", dest_dir)
    task.set_editor_property("destination_name", dest_name)
    task.set_editor_property("automated", True)
    task.set_editor_property("replace_existing", True)
    task.set_editor_property("replace_existing_settings", True)
    task.set_editor_property("save", False)
    try:
        task.set_editor_property("async_", False)
    except Exception:
        pass
    ASSET_TOOLS.import_asset_tasks([task])
    tex = load_asset(asset_path, unreal.Texture2D)
    configure_texture(tex, kind)
    if not EAL.save_loaded_asset(tex, False):
        raise RuntimeError(f"Failed to save texture {asset_path}")
    REPORT["textures"].append({"path": asset_path, "source": str(src), "kind": kind})
    return tex


def import_all_textures(src_root: Path) -> None:
    """Imports every texture needed by the vegetation MIs. Returns nothing; assets are loaded by path."""
    raw = src_root / "Raw"
    prepared_tex = src_root / "Prepared" / "Textures"

    # --- Poly Haven model texture sets (diff -> BC, nor_gl -> N (flipped), arm -> DATA)
    def raw_tex(aid: str, filename: str) -> Path:
        for cand in (raw / aid / filename, raw / aid / "textures" / filename):
            if cand.is_file():
                return cand
        return raw / aid / filename

    ph_models = ["shrub_01", "shrub_02", "shrub_03", "fern_02", "nettle_plant", "grass_medium_02", "grass_bermuda_01"]
    for aid in ph_models:
        dest = f"{PH_TEX_DIR}/{aid}"
        import_texture(raw_tex(aid, f"{aid}_diff_1k.jpg"), dest, f"T_{aid}_D", "BC")
        import_texture(raw_tex(aid, f"{aid}_nor_gl_1k.jpg"), dest, f"T_{aid}_N", "N_GL")
        import_texture(raw_tex(aid, f"{aid}_arm_1k.jpg"), dest, f"T_{aid}_ARM", "DATA")
    # dry straw diffuse variant of grass_medium_02
    import_texture(raw / "grass_medium_02" / "maps" / "grass_medium_02_dry_diff_1k.jpg",
                   f"{PH_TEX_DIR}/grass_medium_02", "T_grass_medium_02_dry_D", "BC")

    # --- Poly Haven bark texture sets (Diffuse / nor_dx / arm / Displacement height)
    for tid in ("bark_brown_02", "pine_bark", "bark_willow_02"):
        d = raw / "Textures" / tid
        dest = f"{PH_TEX_DIR}/{tid}"
        import_texture(d / f"{tid}_Diffuse_1k.jpg", dest, f"T_{tid}_D", "BC")
        import_texture(d / f"{tid}_nor_dx_1k.jpg", dest, f"T_{tid}_N", "N_DX")
        import_texture(d / f"{tid}_arm_1k.jpg", dest, f"T_{tid}_ARM", "DATA")
        height = sorted(d.glob("*Displacement*.jpg"))
        if not height:
            raise RuntimeError(f"Displacement/height map missing for {tid} in {d}")
        # height/displacement -> linear DATA texture: drives cavity albedo/AO/roughness in M_ExoTreeBark
        import_texture(height[0], dest, f"T_{tid}_H", "DATA")

    # --- ambientCG bark / wood sets (Color / NormalDX / packed ARM / Displacement height)
    for cid in ("Bark012", "Bark014", "Wood095"):
        d = raw / "Textures" / cid
        dest = f"{ACG_TEX_DIR}/{cid}"
        import_texture(d / f"{cid}_Color.jpg", dest, f"T_{cid}_D", "BC")
        import_texture(d / f"{cid}_NormalDX.jpg", dest, f"T_{cid}_N", "N_DX")
        import_texture(prepared_tex / f"T_{cid}_ARM.png", dest, f"T_{cid}_ARM", "DATA")
        height = sorted(d.glob("*Displacement*.jpg"))
        if not height:
            raise RuntimeError(f"Displacement/height map missing for {cid} in {d}")
        import_texture(height[0], dest, f"T_{cid}_H", "DATA")

    # --- Grass: Agent I's procedural grass clumps map UV0 (u across the blade, v root->tip) into a
    #     small verified-opaque grass-coloured patch of the species Poly Haven diffuse texture
    #     (GRASS_UV_REGIONS in gen_vegetation_meshes.py / manifest_generated.json -> grass_uv), so the
    #     original MIs/textures are sampled directly at UV0 (GrassUVTiling = 1, GrassUVOffset = 0).

    # --- Composed leaf-card tiles (RGBA: alpha = opacity mask)
    for name in ("T_Leaf_Fir_D", "T_Leaf_Spruce_D", "T_Leaf_Pine_D", "T_Leaf_Birch_D", "T_Leaf_Oak_D", "T_Leaf_Beech_D"):
        import_texture(prepared_tex / f"{name}.png", LEAF_TEX_DIR, name, "BC_ALPHA")

    # --- Derived Frostscape textures (from the read-only pack, see make_frostscape_derived_textures.py)
    fs_derived = src_root / "FrostscapeDerived"
    for name, kind in FS_DERIVED_TEXTURES:
        import_texture(fs_derived / f"{name}.png", FS_TEX_DIR, name, kind)

    # --- Utility textures
    import_texture(prepared_tex / "T_VegFlatNormal.png", COMMON_TEX_DIR, "T_VegFlatNormal", "N_DX")
    import_texture(prepared_tex / "T_VegWhite.png", COMMON_TEX_DIR, "T_VegWhite", "DATA")
    import_texture(prepared_tex / "T_VegArmDefault.png", COMMON_TEX_DIR, "T_VegArmDefault", "DATA")
    log(f"Imported {len(REPORT['textures'])} vegetation textures")


# ===========================================================================
# 3. Materials
# ===========================================================================

class Graph:
    """MaterialEditingLibrary helper with strict error checks."""

    def __init__(self, material, mpc):
        self.material = material
        self.collection = mpc

    def expr(self, suffix: str, x: int, y: int, **props):
        cls = getattr(unreal, f"MaterialExpression{suffix}")
        node = MEL.create_material_expression(self.material, cls, x, y)
        if node is None:
            raise RuntimeError(f"create_material_expression failed for MaterialExpression{suffix}")
        for key, value in props.items():
            try:
                node.set_editor_property(key, value)
            except Exception as exc:
                raise RuntimeError(f"Failed to set MaterialExpression{suffix}.{key}: {exc}") from exc
        return node

    def custom(self, x: int, y: int, code: str, inputs: list[str], out_type: str = "FLOAT3", desc: str = ""):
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

    def link(self, src, outputs, dst, input_name: str) -> str:
        outs = [outputs] if isinstance(outputs, str) else list(outputs)
        for o in outs:
            try:
                if MEL.connect_material_expressions(src, o, dst, input_name):
                    return o
            except Exception:
                continue
        raise RuntimeError(
            f"connect_material_expressions failed: {src.get_name()} {outs} -> {dst.get_name()}[{input_name!r}]"
        )

    def out(self, src, outputs, prop) -> str:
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

    def vector(self, name: str, default_rgb, x: int, y: int):
        a = float(default_rgb[3]) if len(default_rgb) > 3 else 1.0
        return self.expr("VectorParameter", x, y, parameter_name=name,
                         default_value=unreal.LinearColor(default_rgb[0], default_rgb[1], default_rgb[2], a))

    def mpc(self, name: str, x: int, y: int):
        node = self.expr("CollectionParameter", x, y)
        node.set_editor_property("collection", self.collection)
        node.set_editor_property("parameter_name", name)
        return node

    def tex_sample(self, name: str, tex, sampler, x: int, y: int):
        node = self.expr("TextureSampleParameter2D", x, y)
        node.set_editor_property("parameter_name", name)
        node.set_editor_property("texture", tex)
        node.set_editor_property("sampler_type", sampler)
        return node


def ensure_material(name: str):
    """Creates or loads a UMaterial asset; returns (material, created)."""
    EAL.make_directory(MAT_DIR)
    path = f"{MAT_DIR}/{name}"
    mat = load_optional(path)
    created = False
    if mat is not None and not isinstance(mat, unreal.Material):
        raise RuntimeError(f"{path} exists but is not a Material")
    if mat is None:
        mat = ASSET_TOOLS.create_asset(name, MAT_DIR, unreal.Material, unreal.MaterialFactoryNew())
        if mat is None:
            raise RuntimeError(f"Could not create {path}")
        created = True
    return mat, created


def compile_check(mat, path: str, do_compile: bool = True) -> list[str]:
    if not do_compile:
        return []
    errs = []
    try:
        MEL.recompile_material(mat)
        raw_errs = MEL.get_material_error_expressions(mat) or []
        errs = [str(e) for e in raw_errs]
        if errs:
            error(f"{path} compile errors: {errs}")
        else:
            try:
                st = MEL.get_statistics(mat)
                REPORT["materials"][path]["stats"] = {
                    "vertex_instructions": int(getattr(st, "num_vertex_shader_instructions", -1)),
                    "pixel_instructions": int(getattr(st, "num_pixel_shader_instructions", -1)),
                    "samplers": int(getattr(st, "num_samplers", -1)),
                    "pixel_samples": int(getattr(st, "num_pixel_texture_samples", -1)),
                    "vertex_samples": int(getattr(st, "num_vertex_texture_samples", -1)),
                }
                REPORT["materials"][path]["compiled"] = True
                log(f"[compile] {path}: OK stats={REPORT['materials'][path]['stats']}")
            except Exception as exc:
                REPORT["materials"][path]["compiled"] = True
                warn(f"{path} compiled but statistics unavailable: {exc}")
    except RuntimeError as exc:
        if "no renderer" in str(exc).lower():
            warn(f"{path}: compile check deferred (commandlet has no renderer; add -AllowCommandletRendering)")
        else:
            errs = [str(exc)]
            error(f"{path} compile check failed: {exc}")
    except Exception as exc:  # noqa: BLE001
        errs = [str(exc)]
        error(f"{path} compile check failed: {exc}")
    REPORT["materials"][path]["compile_errors"] = errs
    return errs


def renderer_available() -> bool:
    try:
        return "-AllowCommandletRendering" in unreal.SystemLibrary.get_command_line()
    except Exception:
        return True


# ---- HLSL snippets --------------------------------------------------------

HLSL_BARK_WPO = """// Bark wind (natural, slow): small lean of trunk/branches, in phase with the foliage sway (same wave).
// Weight = saturate(max(VC.r, LocalZ / HeightCm)); quadratic cantilever profile; one slow travelling wave
// (~0.09-0.15 Hz) + a slower cross-sway (~0.075 Hz) on the secondary axis. No flutter on wood.
// Near-only: WPO fades to zero between WindFadeStartCm and WindFadeEndCm (camera distance).
float2 wd = WDir.xy;
float2 dir = wd / max(length(wd), 0.0001);
float2 perp = float2(-dir.y, dir.x);
float windN = saturate(WStr);
float gustN = smoothstep(0.0, 1.0, WGust);
float omega = 0.55 * FreqScale;
float w = saturate(max(VCR, LP.z / max(Height, 1.0)));
float swayW = w * w;
float ph = Rand * 6.2831853;
float bp = WTime * omega - dot(WPos.xy, dir) * 0.0016 + LP.z * 0.0006 + ph;
float swayA = sin(bp) + 0.30 * sin(bp * 1.73 + 1.3);
float swayB = sin(bp * 0.83 + 2.1);
float amp = SwayAmp * (0.30 + 0.70 * windN) * (0.72 + 0.38 * gustN);
float2 off = dir * (amp * swayW * swayA) + perp * (amp * 0.30 * swayW * swayB);
float camDist = distance(WPos, CamPos);
float fade = 1.0 - smoothstep(FadeStart, max(FadeEnd, FadeStart + 1.0), camDist);
return float3(off.x, off.y, 0.0) * fade;"""

HLSL_FOLIAGE_WPO = """// Foliage wind (natural, slow): low-frequency crown/branch sway (~0.07-0.15 Hz) + gentle gust-modulated
// leaf/needle flutter (< 1 Hz, small amplitude). Two-sided leaf motion comes from the vertex masks:
//   sway weight w = saturate(max(VC.r, LocalZ / HeightCm)); flutter mask fw = VC.g (fallback: height fraction)
// WorldPosition gives the travelling-wave phase across the world and the camera distance for the near-only
// fade: WPO is full inside WindFadeStartCm and smoothly reaches zero at WindFadeEndCm.
float2 wd = WDir.xy;
float2 dir = wd / max(length(wd), 0.0001);
float2 perp = float2(-dir.y, dir.x);
float windN = saturate(WStr);
float gustN = smoothstep(0.0, 1.0, WGust);
float omega = 0.55 * FreqScale;
float w = saturate(max(VCR, LP.z / max(Height, 1.0)));
float swayW = pow(w, 1.6);
float ph = Rand * 6.2831853;
float bp = WTime * omega - dot(WPos.xy, dir) * 0.0016 + LP.z * 0.0006 + ph;
float swayA = sin(bp) + 0.30 * sin(bp * 1.73 + 1.3);
float swayB = sin(bp * 0.83 + 2.1);
float amp = SwayAmp * (0.30 + 0.70 * windN) * (0.72 + 0.38 * gustN);
float2 off = dir * (amp * swayW * swayA) + perp * (amp * 0.35 * swayW * swayB);
float fwRaw = VCG;
float fw = fwRaw > 0.02 ? saturate(fwRaw) : saturate(LP.z / max(Height, 1.0));
float fl = FlutterAmp * (0.55 + 0.45 * windN) * (0.35 + 0.65 * gustN) * fw;
float fp = WTime * (FlutterFreq * FreqScale) + ph * 3.0 + dot(LP.xy, float2(0.012, 0.007)) + LP.z * 0.015;
float f1 = sin(fp) + 0.35 * sin(fp * 1.37 + 1.1);
float f2 = sin(fp * 0.83 + 2.3);
off += dir * (fl * 0.70 * f1) + perp * (fl * 0.55 * f2);
float camDist = distance(WPos, CamPos);
float fade = 1.0 - smoothstep(FadeStart, max(FadeEnd, FadeStart + 1.0), camDist);
return float3(off.x, off.y, 0.0) * fade;"""

HLSL_GRASS_WPO = """// Grass wind (natural, slow): a rolling meadow wave travelling along WindDir (~0.13 Hz, ~10 m wavelength),
// a softer cross sway, subtle low-frequency blade flutter (< 0.6 Hz) and the radial player push.
// Tip weight w = saturate(max(VC.r, LocalZ / HeightCm)) (VC.r = blade height 0 root -> 1 tip).
// Near-only: WPO is full inside WindFadeStartCm (~11 m) and fades smoothly to zero at WindFadeEndCm (~34 m).
float2 wd = WDir.xy;
float2 dir = wd / max(length(wd), 0.0001);
float2 perp = float2(-dir.y, dir.x);
float windN = saturate(WStr);
float gustN = smoothstep(0.0, 1.0, WGust);
float w = saturate(max(VCR, LP.z / max(Height, 1.0)));
float bendW = pow(w, 1.7);
float ph = Rand * 6.2831853;
float omegaW = 0.80 * FreqScale;
float wavePhase = WTime * omegaW - dot(WPos.xy, dir) * 0.0062 + ph * 0.35;
float wave = 0.5 + 0.5 * sin(wavePhase + 0.6 * sin(wavePhase * 0.5 + ph));
float amp = BendAmp * (0.35 + 0.65 * windN) * (0.65 + 0.35 * gustN);
float2 off = dir * (amp * bendW * (0.55 + 0.45 * wave));
off += perp * (amp * 0.15 * bendW * sin(WTime * omegaW * 0.85 + ph * 1.7 + dot(LP.xy, float2(0.010, 0.013))));
float fl = FlutterAmp * (0.50 + 0.50 * windN) * (0.40 + 0.60 * gustN) * w;
float fp = WTime * (FlutterFreq * FreqScale) + ph * 2.3 + dot(LP.xy, float2(0.06, 0.08)) + LP.z * 0.05;
off += dir * (fl * 0.75 * sin(fp)) + perp * (fl * 0.45 * sin(fp * 0.83 + 1.7));
float2 toP = WPos.xy - PPos.xy;
float dist = length(toP);
float radius = max(PRadius, 1.0);
float pw = saturate(1.0 - dist / radius);
pw = pw * pw * (3.0 - 2.0 * pw) * step(0.5, PRadius);
float2 pdir = dist > 0.01 ? toP / dist : float2(1.0, 0.0);
float push = pw * PStr * 24.0 * pow(w, 1.5);
off += pdir * push;
float drop = 0.28 * length(off) * w;
float camDist = distance(WPos, CamPos);
float fade = 1.0 - smoothstep(FadeStart, max(FadeEnd, FadeStart + 1.0), camDist);
return float3(off.x, off.y, -drop) * fade;"""

HLSL_VALUE_NOISE = """// Cheap 2D value noise (hash lattice + smoothstep interpolation). {P} is the float2 position expression.
float2 ni = floor({P});
float2 nf = frac({P});
nf = nf * nf * (3.0 - 2.0 * nf);
float na = frac(sin(dot(ni, float2(127.1, 311.7))) * 43758.5453);
float nb = frac(sin(dot(ni + float2(1.0, 0.0), float2(127.1, 311.7))) * 43758.5453);
float nc = frac(sin(dot(ni + float2(0.0, 1.0), float2(127.1, 311.7))) * 43758.5453);
float nd = frac(sin(dot(ni + float2(1.0, 1.0), float2(127.1, 311.7))) * 43758.5473);
float {OUT} = lerp(lerp(na, nb, nf.x), lerp(nc, nd, nf.x), nf.y);"""

HLSL_BARK_DETAIL_UV = """// Detail normal UV: tiled bark UV * BarkDetailScale (+ fixed offset so the pattern does not align).
return UV * Scale + float2(0.37, 0.61);"""

HLSL_BARK_BASECOLOR = """// Bark base colour: desat + tint + height cavity darkening + per-instance/world variation + vertex AO.
float lum = dot(C, float3(0.2126, 0.7152, 0.0722));
float3 c = lerp(C, float3(lum, lum, lum), saturate(Desat));
c *= Tint;
float cn = smoothstep(0.12, 0.88, saturate(H));
c *= lerp(1.0, cn, saturate(Relief));
float2 np = WPos.xy * 0.0045 + WPos.z * 0.0031;
""" + HLSL_VALUE_NOISE.format(P="np", OUT="nz") + """
float v = 0.6 * saturate(Rand) + 0.4 * nz;
float k = (v - 0.5) * 2.0;
c *= float3(1.0 + k * Var, 1.0 + k * Var * 0.55, 1.0 - k * Var * 0.35);
c *= lerp(1.0, saturate(VCB), saturate(AOAlbedo));
return c;"""

HLSL_BARK_NORMAL = """// Tangent-space normal: base normal + high-frequency detail normal (whiteout blend), strength controlled.
float3 a = N1 * 2.0 - 1.0;
float3 b = N2 * 2.0 - 1.0;
float3 r = normalize(float3(a.xy * NStr + b.xy * DStr, max(a.z * b.z, 0.05)));
return saturate(r * 0.5 + 0.5);"""

HLSL_BARK_ROUGH = """// Roughness = ARM.g * Scale + Bias + height cavity term (crevices rougher, ridges slightly smoother).
return saturate(R * Scale + Bias + (0.5 - saturate(H)) * 0.45 * saturate(Relief));"""

HLSL_BARK_AO = """// AO = ARM.r * vertex AO * height cavity AO (crevices darken ambient occlusion).
float cn = smoothstep(0.12, 0.88, saturate(H));
return saturate(ArmR * lerp(1.0, saturate(VCB), saturate(AOS)) * lerp(1.0, cn, saturate(Relief) * 0.85));"""

HLSL_FOLIAGE_BASECOLOR = """// Foliage base colour: desat + tint + per-instance/world hue-value variation + top-facing lift
// (top-facing leaves brighter, down-facing petals/rosettes darker -> volumetric crown shading) + vertex AO.
float lum = dot(C, float3(0.2126, 0.7152, 0.0722));
float3 c = lerp(C, float3(lum, lum, lum), saturate(Desat));
c *= Tint;
float2 np = WPos.xy * 0.0045 + WPos.z * 0.0031;
""" + HLSL_VALUE_NOISE.format(P="np", OUT="nz") + """
float v = 0.6 * saturate(Rand) + 0.4 * nz;
float k = (v - 0.5) * 2.0;
c *= float3(1.0 + k * Var, 1.0 + k * Var * 0.55, 1.0 - k * Var * 0.35);
c *= 1.0 + TopLight * (saturate(WN.z) - 0.45 * saturate(-WN.z));
c *= lerp(1.0, saturate(VCB), saturate(AOAlbedo));
return c;"""

HLSL_FOLIAGE_SUBSURFACE = """// Two-Sided Foliage transmission: light through leaves picks up a warm glow. Inner/lower crown leaves
// (low vertex AO in VC.b) transmit less, so dense card/rosette puffs keep contrast instead of glowing
// uniformly at distance.
float ao = lerp(1.0 - saturate(SubAO), 1.0, saturate(VCB));
return BC * SubTint * SubStrength * ao;"""

HLSL_GRASS_BASECOLOR = """// Grass base colour (Agent I Stage 2.5 contract: VC.r = height 0 root..1 tip, VC.g = per-blade phase,
// VC.b = blade shade/AO + colour variation, darker at root -> brighter at tip):
// texture -> desat/tint -> per-blade hue/value variation (VC.g) -> per-instance/world hue-value variation
// -> root-to-tip gradient (VC.r) -> blade shade/AO (VC.b) -> top-facing lift.
float lum = dot(C, float3(0.2126, 0.7152, 0.0722));
float3 c = lerp(C, float3(lum, lum, lum), saturate(Desat));
c *= Tint;
float g = frac(saturate(VCG) * 7.31 + saturate(VCB) * 3.17);
float kg = (g - 0.5) * 2.0;
c *= float3(1.0 + kg * Var * 0.90, 1.0 + kg * Var * 0.50, 1.0 - kg * Var * 0.40);
float2 np = WPos.xy * 0.0045 + WPos.z * 0.0031;
""" + HLSL_VALUE_NOISE.format(P="np", OUT="nz") + """
float v = 0.6 * saturate(Rand) + 0.4 * nz;
float k = (v - 0.5) * 2.0;
c *= float3(1.0 + k * InstVar, 1.0 + k * InstVar * 0.45, 1.0 - k * InstVar * 0.40);
c *= 1.0 + TopLight * saturate(WN.z);
float h = saturate(VCR);
c *= lerp(1.0 - RootDark, 1.0, smoothstep(0.0, 0.8, h));
float tip = h * h;
c *= lerp(float3(1.0, 1.0, 1.0), float3(1.0 + TipWarm, 1.0 + TipWarm * 0.5, 1.0 - TipWarm * 0.7), tip);
c *= lerp(1.0, saturate(VCB), saturate(AOAlbedo));
return c;"""

HLSL_GRASS_SUBSURFACE = """// Grass transmission: backlit blades glow; tips transmit more than roots.
float h = saturate(VCR);
return BC * SubTint * SubStrength * lerp(0.55, 1.15, h);"""

HLSL_NORMAL_STRENGTH = """// Tangent-space normal with adjustable slope strength (1 = source normal).
float3 n = N * 2.0 - 1.0;
n = normalize(float3(n.xy * S, n.z));
return saturate(n * 0.5 + 0.5);"""

HLSL_GRASS_AO = """// AO = ARM.r * vertex blade shade/AO (VC.b) * root AO from height weight (VC.r); tips stay unoccluded.
float h = saturate(VCR);
float rootAO = lerp(1.0 - 0.35 * saturate(AOS), 1.0, smoothstep(0.0, 0.75, h));
return saturate(ArmR * lerp(1.0, saturate(VCB), saturate(AOS)) * rootAO);"""

HLSL_LITE_TINT = """// Far-LOD grass colour: desat + tint + vertex shade/AO. One base-colour look-up, no PBR textures, no WPO.
float lum = dot(C, float3(0.2126, 0.7152, 0.0722));
float3 c = lerp(C, float3(lum, lum, lum), saturate(Desat));
c *= Tint;
c *= lerp(1.0, saturate(VCB), saturate(AOAlbedo));
return c;"""

HLSL_GRASS_UV = """// Base-colour UV remap: UV * GrassUVTiling.xy + GrassUVOffset.xy (identity by default: tiling 1, offset 0).
return UV * Tile.xy + Offset.xy;"""

HLSL_TINT_AO = """// Base colour: optional desaturation, tint, vertex-colour AO on albedo.
float lum = dot(C, float3(0.2126, 0.7152, 0.0722));
float3 c = lerp(C, float3(lum, lum, lum), saturate(Desat));
c *= Tint;
c *= lerp(1.0, saturate(VCB), saturate(AOAlbedo));
return c;"""

HLSL_AO = """// Material AO = ARM.r (AO map) * lerp(1, vertex color B, AOStrength)
return saturate(ArmR * lerp(1.0, saturate(VCB), saturate(AOS)));"""

HLSL_ROUGH = """return saturate(R * Scale + Bias);"""

HLSL_OPACITY = """// Opacity mask: lerp(1, BaseColorTex.a, OpacityMaskStrength). Strength 0 = fully opaque geometry.
return lerp(1.0, A, saturate(S));"""

HLSL_BARK_UV = """// Bark UV tiling: UV0 * BarkTileUV.xy * BarkTextureScale
return UV * Tile.xy * Scale;"""

HLSL_FOLIAGE_UV = """// Foliage UV scale: UV0 * UVScale.xy (Frostscape hemlock/fern/bush meshes use native U/V = 2; our atlases use 1).
return UV * Scale.xy;"""


def _set_mat_prop(mat, prop: str, value, label: str = "") -> bool:
    """Sets a UMaterial editor property; logs (not fails) when the engine build rejects the name."""
    try:
        mat.set_editor_property(prop, value)
        return True
    except Exception as exc:  # noqa: BLE001
        warn(f"{mat.get_name()}: could not set {label or prop} ({exc})")
        return False


def _prep_master(mat, two_sided: bool, blend_mode, used_with_instanced: bool = True,
                 shading=SM_TYPE.MSM_DEFAULT_LIT, used_with_nanite: bool = False) -> None:
    MEL.delete_all_material_expressions(mat)
    mat.set_editor_property("blend_mode", blend_mode)
    mat.set_editor_property("two_sided", two_sided)
    mat.set_editor_property("shading_model", shading)
    mat.set_editor_property("used_with_static_mesh", True)
    mat.set_editor_property("used_with_instanced_static_meshes", used_with_instanced)
    # bUsedWithNanite: required for materials on Nanite meshes (the imported broadleaf trees). Without it the engine
    # logs "missing usage flag Nanite! Default Material will be used in game" and the WPO/wind never shows on Nanite.
    if _set_mat_prop(mat, "used_with_nanite", bool(used_with_nanite), "used_with_nanite"):
        try:
            REPORT.setdefault("material_flags", {}).setdefault(mat.get_name(), {})["used_with_nanite"] = bool(used_with_nanite)
        except Exception:
            pass
    if blend_mode == BM.BLEND_MASKED:
        try:
            mat.set_editor_property("opacity_mask_clip_value", 0.333)
        except Exception as exc:
            warn(f"{mat.get_name()}: could not set opacity_mask_clip_value ({exc})")


def _set_wpo_flags(mat, max_displacement_cm: float) -> None:
    """WPO evaluation / culling hints on a master: always evaluate WPO (our shader does its own near-only fade)
    and declare the maximum WPO extent so culling bounds / Nanite WPO bounds include the sway."""
    flags = {}
    flags["always_evaluate_world_position_offset"] = _set_mat_prop(
        mat, "always_evaluate_world_position_offset", True, "always_evaluate_world_position_offset")
    flags["max_world_position_offset_displacement"] = _set_mat_prop(
        mat, "max_world_position_offset_displacement", float(max_displacement_cm), "max_world_position_offset_displacement")
    try:
        REPORT.setdefault("material_flags", {}).setdefault(mat.get_name(), {}).update(flags)
    except Exception:
        pass


def _default_tex():
    """Default texture objects for the masters (never None so the graphs compile standalone)."""
    d = {
        "D": load_asset(f"{ACG_TEX_DIR}/Bark012/T_Bark012_D", unreal.Texture2D),
        "N": load_asset(f"{ACG_TEX_DIR}/Bark012/T_Bark012_N", unreal.Texture2D),
        "ARM": load_asset(f"{ACG_TEX_DIR}/Bark012/T_Bark012_ARM", unreal.Texture2D),
        "H": load_asset(f"{ACG_TEX_DIR}/Bark012/T_Bark012_H", unreal.Texture2D),
        "LeafD": load_asset(f"{LEAF_TEX_DIR}/T_Leaf_Oak_D", unreal.Texture2D),
        "FlatN": load_asset(f"{COMMON_TEX_DIR}/T_VegFlatNormal", unreal.Texture2D),
        "ArmDef": load_asset(f"{COMMON_TEX_DIR}/T_VegArmDefault", unreal.Texture2D),
        "GrassD": load_asset(f"{PH_TEX_DIR}/grass_medium_02/T_grass_medium_02_D", unreal.Texture2D),
        "GrassN": load_asset(f"{PH_TEX_DIR}/grass_medium_02/T_grass_medium_02_N", unreal.Texture2D),
        "GrassARM": load_asset(f"{PH_TEX_DIR}/grass_medium_02/T_grass_medium_02_ARM", unreal.Texture2D),
    }
    return d


def build_bark_master(mpc, do_compile: bool):
    name = "M_ExoTreeBark"
    path = f"{MAT_DIR}/{name}"
    mat, _ = ensure_material(name)
    REPORT["materials"][path] = {"kind": "master", "blend": "OPAQUE", "two_sided": False, "shading": "DEFAULT_LIT"}
    try:
        _prep_master(mat, False, BM.BLEND_OPAQUE, used_with_nanite=True)   # bark is used on Nanite broadleaf trees
        _set_wpo_flags(mat, 12.0)                                          # small bark lean (~4-6 cm at the top)
        g = Graph(mat, mpc)
        t = _default_tex()

        # --- Inputs
        uv0 = g.expr("TextureCoordinate", -3000, 1000)
        vc = g.expr("VertexColor", -3000, 650)
        lp = g.expr("LocalPosition", -3000, 250)
        wp = g.expr("WorldPosition", -3000, 0)
        cam = g.expr("CameraPositionWS", -3000, -50)
        pir = g.expr("PerInstanceRandom", -3000, -100)

        p_tile = g.vector("BarkTileUV", (2.0, 12.0, 1.0), -2700, 1250)
        p_scale = g.scalar("BarkTextureScale", 1.0, -2700, 1450)
        uv_calc = g.custom(-2300, 1050, HLSL_BARK_UV, ["UV", "Tile", "Scale"], "FLOAT2", "Bark UV tiling")
        g.link(uv0, "", uv_calc, "UV")
        g.link(p_tile, ["RGB", "RGBA", ""], uv_calc, "Tile")
        g.link(p_scale, "", uv_calc, "Scale")

        # Detail normal UV: tiled UV * BarkDetailScale (decorrelated) for the second, high-frequency normal sample.
        p_dscale = g.scalar("BarkDetailScale", 3.5, -2300, 1350)
        uv_det = g.custom(-2050, 1300, HLSL_BARK_DETAIL_UV, ["UV", "Scale"], "FLOAT2", "Bark detail UV")
        g.link(uv_calc, "", uv_det, "UV")
        g.link(p_dscale, "", uv_det, "Scale")

        s_base = g.tex_sample("BaseColorTex", t["D"], ST.SAMPLERTYPE_COLOR, -1750, -700)
        s_nrm = g.tex_sample("NormalTex", t["N"], ST.SAMPLERTYPE_NORMAL, -1750, -300)
        s_arm = g.tex_sample("ARMTex", t["ARM"], ST.SAMPLERTYPE_LINEAR_COLOR, -1750, 100)
        s_hgt = g.tex_sample("HeightTex", t["H"], ST.SAMPLERTYPE_LINEAR_COLOR, -1750, 450)
        for s in (s_base, s_nrm, s_arm, s_hgt):
            g.link(uv_calc, "", s, "UVs")
        # second sample of NormalTex at detail UV scale (same texture parameter, shared sampler)
        s_nrm2 = g.tex_sample("NormalTex", t["N"], ST.SAMPLERTYPE_NORMAL, -1750, -1100)
        g.link(uv_det, "", s_nrm2, "UVs")

        # --- Normal: base normal + high-frequency detail normal (strength controlled by parameters)
        p_nstr = g.scalar("BarkNormalStrength", 1.15, -1750, -1350)
        p_dstr = g.scalar("BarkDetailStrength", 0.85, -1750, -1450)
        c_nrm = g.custom(-1100, -1100, HLSL_BARK_NORMAL, ["N1", "N2", "NStr", "DStr"], "FLOAT3", "Bark Normal (detail blend)")
        g.link(s_nrm, ["RGB"], c_nrm, "N1")
        g.link(s_nrm2, ["RGB"], c_nrm, "N2")
        g.link(p_nstr, "", c_nrm, "NStr")
        g.link(p_dstr, "", c_nrm, "DStr")
        g.out(c_nrm, "", MP.MP_NORMAL)

        # --- Base colour (desat + tint + height cavity + per-instance/world variation + vertex AO)
        p_tint = g.vector("BaseColorTint", (1.0, 1.0, 1.0), -1750, -1700)
        p_desat = g.scalar("Desaturation", 0.0, -1750, -1800)
        p_aoalb = g.scalar("AOAlbedoStrength", 0.45, -1750, -1900)
        p_relief = g.scalar("BarkRelief", 0.55, -1750, -2000)
        p_ivar = g.scalar("BarkInstanceVariation", 0.16, -1750, -2100)
        c_bc = g.custom(-1100, -1700, HLSL_BARK_BASECOLOR,
                        ["C", "H", "VCB", "Tint", "Desat", "AOAlbedo", "Relief", "Rand", "WPos", "Var"],
                        "FLOAT3", "Bark BaseColor")
        g.link(s_base, ["RGB", "RGBA"], c_bc, "C")
        g.link(s_hgt, ["R", "RGB", "RGBA"], c_bc, "H")
        g.link(vc, "B", c_bc, "VCB")
        g.link(p_tint, ["RGB", "RGBA", ""], c_bc, "Tint")
        g.link(p_desat, "", c_bc, "Desat")
        g.link(p_aoalb, "", c_bc, "AOAlbedo")
        g.link(p_relief, "", c_bc, "Relief")
        g.link(pir, "", c_bc, "Rand")
        g.link(wp, ["XYZ"], c_bc, "WPos")
        g.link(p_ivar, "", c_bc, "Var")
        g.out(c_bc, "", MP.MP_BASE_COLOR)

        # --- Metallic
        c_metal = g.expr("Constant", -900, -200, r=0.0)
        g.out(c_metal, "", MP.MP_METALLIC)

        # --- Roughness (ARM.g * scale + bias + height cavity term)
        p_rscale = g.scalar("RoughnessScale", 1.0, -1750, 300)
        p_rbias = g.scalar("RoughnessBias", 0.0, -1750, 400)
        c_rough = g.custom(-1000, 300, HLSL_BARK_ROUGH, ["R", "H", "Scale", "Bias", "Relief"], "FLOAT1", "Bark Roughness")
        g.link(s_arm, ["G"], c_rough, "R")
        g.link(s_hgt, ["R", "RGB", "RGBA"], c_rough, "H")
        g.link(p_rscale, "", c_rough, "Scale")
        g.link(p_rbias, "", c_rough, "Bias")
        g.link(p_relief, "", c_rough, "Relief")
        g.out(c_rough, "", MP.MP_ROUGHNESS)

        # --- AO (ARM.r * vertex AO * height cavity)
        p_aos = g.scalar("AOStrength", 0.8, -1750, 600)
        c_ao = g.custom(-1000, 550, HLSL_BARK_AO, ["ArmR", "H", "VCB", "AOS", "Relief"], "FLOAT1", "Bark AO")
        g.link(s_arm, ["R"], c_ao, "ArmR")
        g.link(s_hgt, ["R", "RGB", "RGBA"], c_ao, "H")
        g.link(vc, "B", c_ao, "VCB")
        g.link(p_aos, "", c_ao, "AOS")
        g.link(p_relief, "", c_ao, "Relief")
        g.out(c_ao, "", MP.MP_AMBIENT_OCCLUSION)

        # --- WPO (natural slow lean + near-only camera-distance fade)
        p_sway = g.scalar("SwayAmplitudeCm", 5.0, -1750, 800)
        p_height = g.scalar("HeightCm", 1500.0, -1750, 900)
        p_fstart = g.scalar("WindFadeStartCm", 4000.0, -1750, 1000)
        p_fend = g.scalar("WindFadeEndCm", 10000.0, -1750, 1100)
        p_fscale = g.scalar("SwayFrequencyScale", 1.0, -1750, 1200)
        m_wdir = g.mpc("WindDir", -3000, -400)
        m_wstr = g.mpc("WindStrength", -3000, -500)
        m_wgust = g.mpc("Gust", -3000, -600)
        m_wtime = g.mpc("WindTime", -3000, -700)
        c_wpo = g.custom(-800, 700, HLSL_BARK_WPO,
                         ["LP", "WPos", "CamPos", "VCR", "Rand", "WDir", "WStr", "WGust", "WTime", "SwayAmp", "Height",
                          "FadeStart", "FadeEnd", "FreqScale"],
                         "FLOAT3", "Bark WPO")
        g.link(lp, ["XYZ"], c_wpo, "LP")
        g.link(wp, ["XYZ"], c_wpo, "WPos")
        g.link(cam, ["XYZ", "RGB", ""], c_wpo, "CamPos")
        g.link(vc, "R", c_wpo, "VCR")
        g.link(pir, "", c_wpo, "Rand")
        g.link(m_wdir, "", c_wpo, "WDir")
        g.link(m_wstr, "", c_wpo, "WStr")
        g.link(m_wgust, "", c_wpo, "WGust")
        g.link(m_wtime, "", c_wpo, "WTime")
        g.link(p_sway, "", c_wpo, "SwayAmp")
        g.link(p_height, "", c_wpo, "Height")
        g.link(p_fstart, "", c_wpo, "FadeStart")
        g.link(p_fend, "", c_wpo, "FadeEnd")
        g.link(p_fscale, "", c_wpo, "FreqScale")
        g.out(c_wpo, "", MP.MP_WORLD_POSITION_OFFSET)

        _layout(mat)
        compile_check(mat, path, do_compile)
    except Exception as exc:  # noqa: BLE001
        error(f"Building {path} failed: {exc}\n{traceback.format_exc()}")
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def build_foliage_master(mpc, do_compile: bool):
    name = "M_ExoTreeFoliage"
    path = f"{MAT_DIR}/{name}"
    mat, _ = ensure_material(name)
    REPORT["materials"][path] = {"kind": "master", "blend": "MASKED", "two_sided": True, "shading": "TWO_SIDED_FOLIAGE"}
    try:
        if MP_SUBSURFACE_COLOR is None:
            raise RuntimeError("unreal.MaterialProperty.MP_SUBSURFACE_COLOR is not available in this engine build")
        _prep_master(mat, True, BM.BLEND_MASKED, shading=SM_TYPE.MSM_TWO_SIDED_FOLIAGE, used_with_nanite=True)
        _set_wpo_flags(mat, 45.0)   # crown tip sway up to ~25 cm + flutter, keeps Nanite/frustum bounds valid
        g = Graph(mat, mpc)
        t = _default_tex()

        uv0 = g.expr("TextureCoordinate", -3000, 1050)
        vc = g.expr("VertexColor", -3000, 700)
        lp = g.expr("LocalPosition", -3000, 250)
        wp = g.expr("WorldPosition", -3000, 0)
        cam = g.expr("CameraPositionWS", -3000, -60)
        wn = g.expr("VertexNormalWS", -3000, -150)
        pir = g.expr("PerInstanceRandom", -3000, -300)

        p_uvscale = g.vector("UVScale", (1.0, 1.0, 1.0), -2000, 1600)
        uv_calc = g.custom(-1720, 1050, HLSL_FOLIAGE_UV, ["UV", "Scale"], "FLOAT2", "Foliage UV scale")
        g.link(uv0, "", uv_calc, "UV")
        g.link(p_uvscale, ["RGB", "RGBA", ""], uv_calc, "Scale")
        s_base = g.tex_sample("BaseColorTex", t["LeafD"], ST.SAMPLERTYPE_COLOR, -2000, -700)
        s_nrm = g.tex_sample("NormalTex", t["FlatN"], ST.SAMPLERTYPE_NORMAL, -2000, -300)
        s_arm = g.tex_sample("ARMTex", t["ArmDef"], ST.SAMPLERTYPE_LINEAR_COLOR, -2000, 100)
        for s in (s_base, s_nrm, s_arm):
            g.link(uv_calc, "", s, "UVs")

        # --- Base colour (desat + tint + per-instance/world hue-value variation + top-facing lift + vertex AO)
        p_tint = g.vector("BaseColorTint", (1.0, 1.0, 1.0), -2000, -1000)
        p_desat = g.scalar("Desaturation", 0.0, -2000, -1150)
        p_aoalb = g.scalar("AOAlbedoStrength", 0.35, -2000, -1250)
        p_ivar = g.scalar("InstanceVariation", 0.18, -2000, -1350)
        p_top = g.scalar("TopLightBoost", 0.14, -2000, -1450)
        c_bc = g.custom(-1200, -1000, HLSL_FOLIAGE_BASECOLOR,
                        ["C", "VCB", "Tint", "Desat", "AOAlbedo", "Rand", "WPos", "WN", "Var", "TopLight"],
                        "FLOAT3", "Foliage BaseColor")
        g.link(s_base, ["RGB", "RGBA"], c_bc, "C")
        g.link(vc, "B", c_bc, "VCB")
        g.link(p_tint, ["RGB", "RGBA", ""], c_bc, "Tint")
        g.link(p_desat, "", c_bc, "Desat")
        g.link(p_aoalb, "", c_bc, "AOAlbedo")
        g.link(pir, "", c_bc, "Rand")
        g.link(wp, ["XYZ"], c_bc, "WPos")
        g.link(wn, ["XYZ", "RGB", ""], c_bc, "WN")
        g.link(p_ivar, "", c_bc, "Var")
        g.link(p_top, "", c_bc, "TopLight")
        g.out(c_bc, "", MP.MP_BASE_COLOR)

        # --- Subsurface transmission (Two-Sided Foliage shading model): leaf base colour * warm tint * strength
        #     * vertex-AO factor (inner/lower crown transmits less -> contrast at distance, no uniform glow)
        p_subtint = g.vector("SubsurfaceTint", (1.0, 1.10, 0.45), -2000, -1600)
        p_substr = g.scalar("SubsurfaceStrength", 0.85, -2000, -1750)
        p_subao = g.scalar("SubsurfaceAOStrength", 0.6, -2000, -1850)
        c_sub = g.custom(-1200, -1500, HLSL_FOLIAGE_SUBSURFACE,
                         ["BC", "VCB", "SubTint", "SubStrength", "SubAO"], "FLOAT3", "Foliage Subsurface")
        g.link(c_bc, "", c_sub, "BC")
        g.link(vc, "B", c_sub, "VCB")
        g.link(p_subtint, ["RGB", "RGBA", ""], c_sub, "SubTint")
        g.link(p_substr, "", c_sub, "SubStrength")
        g.link(p_subao, "", c_sub, "SubAO")
        g.out(c_sub, "", MP_SUBSURFACE_COLOR)

        # --- Opacity mask
        p_opac = g.scalar("OpacityMaskStrength", 1.0, -2000, 450)
        c_op = g.custom(-1200, 450, HLSL_OPACITY, ["A", "S"], "FLOAT1", "Foliage Opacity Mask")
        g.link(s_base, ["A"], c_op, "A")
        g.link(p_opac, "", c_op, "S")
        g.out(c_op, "", MP.MP_OPACITY_MASK)

        # --- Normal (strength controlled; flat normal for leaf cards -> identity) / Metallic
        p_nstr = g.scalar("NormalStrength", 1.10, -2000, -200)
        c_nrm = g.custom(-1200, -250, HLSL_NORMAL_STRENGTH, ["N", "S"], "FLOAT3", "Foliage Normal")
        g.link(s_nrm, ["RGB"], c_nrm, "N")
        g.link(p_nstr, "", c_nrm, "S")
        g.out(c_nrm, ["", "RGB"], MP.MP_NORMAL)
        c_metal = g.expr("Constant", -1100, -100, r=0.0)
        g.out(c_metal, "", MP.MP_METALLIC)

        # --- Roughness
        p_rscale = g.scalar("RoughnessScale", 1.0, -2000, 300)
        p_rbias = g.scalar("RoughnessBias", 0.0, -2000, 400)
        c_rough = g.custom(-1200, 100, HLSL_ROUGH, ["R", "Scale", "Bias"], "FLOAT1", "Foliage Roughness")
        g.link(s_arm, ["G"], c_rough, "R")
        g.link(p_rscale, "", c_rough, "Scale")
        g.link(p_rbias, "", c_rough, "Bias")
        g.out(c_rough, "", MP.MP_ROUGHNESS)

        # --- AO
        p_aos = g.scalar("AOStrength", 0.75, -2000, 600)
        c_ao = g.custom(-1200, 650, HLSL_AO, ["ArmR", "VCB", "AOS"], "FLOAT1", "Foliage AO")
        g.link(s_arm, ["R"], c_ao, "ArmR")
        g.link(vc, "B", c_ao, "VCB")
        g.link(p_aos, "", c_ao, "AOS")
        g.out(c_ao, "", MP.MP_AMBIENT_OCCLUSION)

        # --- WPO (natural slow crown sway + gentle flutter + near-only camera-distance fade)
        p_sway = g.scalar("SwayAmplitudeCm", 20.0, -2000, 800)
        p_height = g.scalar("HeightCm", 1500.0, -2000, 900)
        p_flamp = g.scalar("FlutterAmplitudeCm", 2.6, -2000, 1000)
        p_flfreq = g.scalar("FlutterFrequency", 3.4, -2000, 1100)
        p_fstart = g.scalar("WindFadeStartCm", 4000.0, -2000, 1200)
        p_fend = g.scalar("WindFadeEndCm", 10000.0, -2000, 1300)
        p_fscale = g.scalar("SwayFrequencyScale", 1.0, -2000, 1400)
        m_wdir = g.mpc("WindDir", -3000, -500)
        m_wstr = g.mpc("WindStrength", -3000, -600)
        m_wgust = g.mpc("Gust", -3000, -700)
        m_wtime = g.mpc("WindTime", -3000, -800)
        c_wpo = g.custom(-800, 800, HLSL_FOLIAGE_WPO,
                         ["LP", "WPos", "CamPos", "VCR", "VCG", "Rand", "WDir", "WStr", "WGust", "WTime", "SwayAmp",
                          "Height", "FlutterAmp", "FlutterFreq", "FadeStart", "FadeEnd", "FreqScale"],
                         "FLOAT3", "Foliage WPO")
        g.link(lp, ["XYZ"], c_wpo, "LP")
        g.link(wp, ["XYZ"], c_wpo, "WPos")
        g.link(cam, ["XYZ", "RGB", ""], c_wpo, "CamPos")
        g.link(vc, "R", c_wpo, "VCR")
        g.link(vc, "G", c_wpo, "VCG")
        g.link(pir, "", c_wpo, "Rand")
        g.link(m_wdir, "", c_wpo, "WDir")
        g.link(m_wstr, "", c_wpo, "WStr")
        g.link(m_wgust, "", c_wpo, "WGust")
        g.link(m_wtime, "", c_wpo, "WTime")
        g.link(p_sway, "", c_wpo, "SwayAmp")
        g.link(p_height, "", c_wpo, "Height")
        g.link(p_flamp, "", c_wpo, "FlutterAmp")
        g.link(p_flfreq, "", c_wpo, "FlutterFreq")
        g.link(p_fstart, "", c_wpo, "FadeStart")
        g.link(p_fend, "", c_wpo, "FadeEnd")
        g.link(p_fscale, "", c_wpo, "FreqScale")
        g.out(c_wpo, "", MP.MP_WORLD_POSITION_OFFSET)

        _layout(mat)
        compile_check(mat, path, do_compile)
    except Exception as exc:  # noqa: BLE001
        error(f"Building {path} failed: {exc}\n{traceback.format_exc()}")
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def build_grass_master(mpc, do_compile: bool):
    name = "M_ExoGrass"
    path = f"{MAT_DIR}/{name}"
    mat, _ = ensure_material(name)
    REPORT["materials"][path] = {"kind": "master", "blend": "MASKED", "two_sided": True, "shading": "TWO_SIDED_FOLIAGE"}
    try:
        if MP_SUBSURFACE_COLOR is None:
            raise RuntimeError("unreal.MaterialProperty.MP_SUBSURFACE_COLOR is not available in this engine build")
        _prep_master(mat, True, BM.BLEND_MASKED, shading=SM_TYPE.MSM_TWO_SIDED_FOLIAGE, used_with_nanite=False)
        _set_wpo_flags(mat, 65.0)   # bend <= 28 cm + push <= 20 cm, keeps culling bounds valid
        g = Graph(mat, mpc)
        t = _default_tex()

        uv0 = g.expr("TextureCoordinate", -3200, 1100)
        vc = g.expr("VertexColor", -3200, 750)
        lp = g.expr("LocalPosition", -3200, 300)
        wp = g.expr("WorldPosition", -3200, 50)
        cam = g.expr("CameraPositionWS", -3200, -40)
        wn = g.expr("VertexNormalWS", -3200, -150)
        pir = g.expr("PerInstanceRandom", -3200, -350)

        # Base-colour UV remap: UV0 * GrassUVTiling.xy + GrassUVOffset.xy (identity by default).
        # Used to point the procedural blade UVs (u across, v root->tip) at an opaque grass-coloured
        # region of the base texture (or a full-tile opaque grass blade tile, which needs no remap).
        p_uvtile = g.vector("GrassUVTiling", (1.0, 1.0, 1.0), -2500, 1400)
        p_uvoff = g.vector("GrassUVOffset", (0.0, 0.0, 0.0), -2500, 1500)
        uv_base = g.custom(-2200, 1150, HLSL_GRASS_UV, ["UV", "Tile", "Offset"], "FLOAT2", "Grass BaseColor UV remap")
        g.link(uv0, "", uv_base, "UV")
        g.link(p_uvtile, ["RGB", "RGBA", ""], uv_base, "Tile")
        g.link(p_uvoff, ["RGB", "RGBA", ""], uv_base, "Offset")

        s_base = g.tex_sample("BaseColorTex", t["GrassD"], ST.SAMPLERTYPE_COLOR, -1800, -800)
        s_nrm = g.tex_sample("NormalTex", t["GrassN"], ST.SAMPLERTYPE_NORMAL, -1800, -350)
        s_arm = g.tex_sample("ARMTex", t["GrassARM"], ST.SAMPLERTYPE_LINEAR_COLOR, -1800, 50)
        g.link(uv_base, "", s_base, "UVs")
        g.link(uv0, "", s_nrm, "UVs")
        g.link(uv0, "", s_arm, "UVs")

        # --- Base colour (texture -> tint -> per-blade G/B variation -> instance/world variation -> root/tip gradient)
        p_tint = g.vector("BaseColorTint", (1.0, 1.0, 1.0), -1800, -1100)
        p_desat = g.scalar("Desaturation", 0.0, -1800, -1250)
        p_aoalb = g.scalar("AOAlbedoStrength", 0.55, -1800, -1300)
        p_var = g.scalar("VariationStrength", 0.22, -1800, -1350)
        p_ivar = g.scalar("InstanceVariation", 0.22, -1800, -1450)
        p_rootdark = g.scalar("RootDarkening", 0.42, -1800, -1550)
        p_tipwarm = g.scalar("TipWarmth", 0.35, -1800, -1650)
        p_top = g.scalar("TopLightBoost", 0.10, -1800, -1750)
        grass_tint = g.custom(
            -1100, -1100, HLSL_GRASS_BASECOLOR,
            ["C", "VCR", "VCG", "VCB", "Rand", "WPos", "WN", "Tint", "Desat", "AOAlbedo", "Var", "InstVar",
             "RootDark", "TipWarm", "TopLight"], "FLOAT3", "Grass BaseColor")
        g.link(s_base, ["RGB", "RGBA"], grass_tint, "C")
        g.link(vc, "R", grass_tint, "VCR")
        g.link(vc, "G", grass_tint, "VCG")
        g.link(vc, "B", grass_tint, "VCB")
        g.link(pir, "", grass_tint, "Rand")
        g.link(wp, ["XYZ"], grass_tint, "WPos")
        g.link(wn, ["XYZ", "RGB", ""], grass_tint, "WN")
        g.link(p_tint, ["RGB", "RGBA", ""], grass_tint, "Tint")
        g.link(p_desat, "", grass_tint, "Desat")
        g.link(p_aoalb, "", grass_tint, "AOAlbedo")
        g.link(p_var, "", grass_tint, "Var")
        g.link(p_ivar, "", grass_tint, "InstVar")
        g.link(p_rootdark, "", grass_tint, "RootDark")
        g.link(p_tipwarm, "", grass_tint, "TipWarm")
        g.link(p_top, "", grass_tint, "TopLight")
        g.out(grass_tint, "", MP.MP_BASE_COLOR)

        # --- Subsurface transmission (Two-Sided Foliage): backlit blades glow, tips transmit more
        p_subtint = g.vector("SubsurfaceTint", (1.0, 1.06, 0.42), -1800, -1900)
        p_substr = g.scalar("SubsurfaceStrength", 0.9, -1800, -2050)
        c_sub = g.custom(-1100, -1550, HLSL_GRASS_SUBSURFACE, ["BC", "VCR", "SubTint", "SubStrength"],
                         "FLOAT3", "Grass Subsurface")
        g.link(grass_tint, "", c_sub, "BC")
        g.link(vc, "R", c_sub, "VCR")
        g.link(p_subtint, ["RGB", "RGBA", ""], c_sub, "SubTint")
        g.link(p_substr, "", c_sub, "SubStrength")
        g.out(c_sub, "", MP_SUBSURFACE_COLOR)

        # --- Opacity mask (0 = opaque geometry blades)
        p_opac = g.scalar("OpacityMaskStrength", 0.0, -1800, 450)
        c_op = g.custom(-1200, 450, HLSL_OPACITY, ["A", "S"], "FLOAT1", "Grass Opacity Mask")
        g.link(s_base, ["A"], c_op, "A")
        g.link(p_opac, "", c_op, "S")
        g.out(c_op, "", MP.MP_OPACITY_MASK)

        # --- Normal (strength controlled) / Metallic
        p_nstr = g.scalar("NormalStrength", 1.0, -1800, -200)
        c_nrm = g.custom(-1200, -250, HLSL_NORMAL_STRENGTH, ["N", "S"], "FLOAT3", "Grass Normal")
        g.link(s_nrm, ["RGB"], c_nrm, "N")
        g.link(p_nstr, "", c_nrm, "S")
        g.out(c_nrm, ["", "RGB"], MP.MP_NORMAL)
        c_metal = g.expr("Constant", -1100, -100, r=0.0)
        g.out(c_metal, "", MP.MP_METALLIC)

        # --- Roughness
        p_rscale = g.scalar("RoughnessScale", 1.0, -1800, 300)
        p_rbias = g.scalar("RoughnessBias", 0.0, -1800, 400)
        c_rough = g.custom(-1200, 100, HLSL_ROUGH, ["R", "Scale", "Bias"], "FLOAT1", "Grass Roughness")
        g.link(s_arm, ["G"], c_rough, "R")
        g.link(p_rscale, "", c_rough, "Scale")
        g.link(p_rbias, "", c_rough, "Bias")
        g.out(c_rough, "", MP.MP_ROUGHNESS)

        # --- AO (ARM.r * blade shade/AO (VC.b) * root AO from height weight (VC.r))
        p_aos = g.scalar("AOStrength", 0.8, -1800, 600)
        c_ao = g.custom(-1200, 650, HLSL_GRASS_AO, ["ArmR", "VCR", "VCB", "AOS"], "FLOAT1", "Grass AO")
        g.link(s_arm, ["R"], c_ao, "ArmR")
        g.link(vc, "R", c_ao, "VCR")
        g.link(vc, "B", c_ao, "VCB")
        g.link(p_aos, "", c_ao, "AOS")
        g.out(c_ao, "", MP.MP_AMBIENT_OCCLUSION)

        # --- WPO (slow rolling meadow wave + soft flutter + player push, near-only camera-distance fade)
        p_bend = g.scalar("BendAmplitudeCm", 22.0, -1800, 800)
        p_height = g.scalar("HeightCm", 40.0, -1800, 900)
        p_flamp = g.scalar("FlutterAmplitudeCm", 2.4, -1800, 1000)
        p_flfreq = g.scalar("FlutterFrequency", 3.6, -1800, 1100)
        p_fstart = g.scalar("WindFadeStartCm", 1100.0, -1800, 1200)
        p_fend = g.scalar("WindFadeEndCm", 3400.0, -1800, 1300)
        p_fscale = g.scalar("SwayFrequencyScale", 1.0, -1800, 1400)
        m_wdir = g.mpc("WindDir", -3200, -500)
        m_wstr = g.mpc("WindStrength", -3200, -600)
        m_wgust = g.mpc("Gust", -3200, -700)
        m_wtime = g.mpc("WindTime", -3200, -800)
        m_ppos = g.mpc("PlayerPos", -3200, -900)
        m_prad = g.mpc("PlayerPushRadius", -3200, -1000)
        m_pstr = g.mpc("PlayerPushStrength", -3200, -1100)
        c_wpo = g.custom(-800, 800, HLSL_GRASS_WPO,
                         ["LP", "WPos", "CamPos", "VCR", "Rand", "WDir", "WStr", "WGust", "WTime", "PPos", "PRadius",
                          "PStr", "BendAmp", "Height", "FlutterAmp", "FlutterFreq", "FadeStart", "FadeEnd", "FreqScale"],
                         "FLOAT3", "Grass WPO")
        g.link(lp, ["XYZ"], c_wpo, "LP")
        g.link(wp, ["XYZ"], c_wpo, "WPos")
        g.link(cam, ["XYZ", "RGB", ""], c_wpo, "CamPos")
        g.link(vc, "R", c_wpo, "VCR")
        g.link(pir, "", c_wpo, "Rand")
        g.link(m_wdir, "", c_wpo, "WDir")
        g.link(m_wstr, "", c_wpo, "WStr")
        g.link(m_wgust, "", c_wpo, "WGust")
        g.link(m_wtime, "", c_wpo, "WTime")
        g.link(m_ppos, "", c_wpo, "PPos")
        g.link(m_prad, "", c_wpo, "PRadius")
        g.link(m_pstr, "", c_wpo, "PStr")
        g.link(p_bend, "", c_wpo, "BendAmp")
        g.link(p_height, "", c_wpo, "Height")
        g.link(p_flamp, "", c_wpo, "FlutterAmp")
        g.link(p_flfreq, "", c_wpo, "FlutterFreq")
        g.link(p_fstart, "", c_wpo, "FadeStart")
        g.link(p_fend, "", c_wpo, "FadeEnd")
        g.link(p_fscale, "", c_wpo, "FreqScale")
        g.out(c_wpo, "", MP.MP_WORLD_POSITION_OFFSET)

        _layout(mat)
        compile_check(mat, path, do_compile)
    except Exception as exc:  # noqa: BLE001
        error(f"Building {path} failed: {exc}\n{traceback.format_exc()}")
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def build_grass_far_master(mpc, do_compile: bool):
    """Cheap far-LOD grass master (M_ExoGrassFar): Masked, TwoSided, Default Lit, ONE base-colour/opacity texture
    sample, constant roughness, vertex-colour shade, NO subsurface, NO normal/ARM textures, NO World Position
    Offset (no wind, no flutter, no push, no PerInstanceRandom). Used by the low-LOD grass HISM components
    (runtime assigns MI_Grass_<meadow|tall|dry>_far) -> minimal pixel & vertex shader cost at distance."""
    name = "M_ExoGrassFar"
    path = f"{MAT_DIR}/{name}"
    mat, _ = ensure_material(name)
    REPORT["materials"][path] = {"kind": "master", "blend": "MASKED", "two_sided": True, "shading": "DEFAULT_LIT",
                                 "far_lod": True, "wpo": False}
    try:
        _prep_master(mat, True, BM.BLEND_MASKED, used_with_nanite=False)
        _set_mat_prop(mat, "always_evaluate_world_position_offset", False)
        g = Graph(mat, mpc)
        t = _default_tex()

        vc = g.expr("VertexColor", -1600, 350)
        s_base = g.tex_sample("BaseColorTex", t["GrassD"], ST.SAMPLERTYPE_COLOR, -1400, -100)

        p_tint = g.vector("BaseColorTint", (1.0, 1.0, 1.0), -1400, 350)
        p_desat = g.scalar("Desaturation", 0.0, -1400, 200)
        p_aoalb = g.scalar("AOAlbedoStrength", 0.55, -1400, 100)
        c_bc = g.custom(-800, 0, HLSL_LITE_TINT, ["C", "VCB", "Tint", "Desat", "AOAlbedo"], "FLOAT3", "GrassFar BaseColor")
        g.link(s_base, ["RGB", "RGBA"], c_bc, "C")
        g.link(vc, "B", c_bc, "VCB")
        g.link(p_tint, ["RGB", "RGBA", ""], c_bc, "Tint")
        g.link(p_desat, "", c_bc, "Desat")
        g.link(p_aoalb, "", c_bc, "AOAlbedo")
        g.out(c_bc, "", MP.MP_BASE_COLOR)

        p_opac = g.scalar("OpacityMaskStrength", 0.0, -1400, -250)
        c_op = g.custom(-800, -200, HLSL_OPACITY, ["A", "S"], "FLOAT1", "GrassFar Opacity Mask")
        g.link(s_base, ["A"], c_op, "A")
        g.link(p_opac, "", c_op, "S")
        g.out(c_op, "", MP.MP_OPACITY_MASK)

        g.out(g.expr("Constant", -800, -350, r=0.0), "", MP.MP_METALLIC)
        g.out(g.expr("Constant", -800, -450, r=0.86), "", MP.MP_ROUGHNESS)
        # Deliberately no Normal / AO texture / Emissive / World Position Offset: the far LOD is static + 1 sample.

        _layout(mat)
        compile_check(mat, path, do_compile)
    except Exception as exc:  # noqa: BLE001
        error(f"Building {path} failed: {exc}\n{traceback.format_exc()}")
    if not EAL.save_loaded_asset(mat, False):
        error(f"Failed to save {path}")
    return mat


def _layout(mat) -> None:
    try:
        MEL.layout_material_expressions(mat)
        MEL.set_material_root_node_position(mat, -200, 0)
    except Exception as exc:
        log(f"Graph layout skipped for {mat.get_name()}: {exc}")


# ===========================================================================
# 4. Material instances
# ===========================================================================

def ensure_mi(name: str, parent):
    EAL.make_directory(MAT_DIR)
    path = f"{MAT_DIR}/{name}"
    mi = load_optional(path)
    if mi is not None and not isinstance(mi, unreal.MaterialInstanceConstant):
        raise RuntimeError(f"{path} exists but is not a MaterialInstanceConstant")
    if mi is None:
        mi = ASSET_TOOLS.create_asset(name, MAT_DIR, unreal.MaterialInstanceConstant,
                                      unreal.MaterialInstanceConstantFactoryNew())
        if mi is None:
            raise RuntimeError(f"Could not create {path}")
    else:
        MEL.clear_all_material_instance_parameters(mi)
    MEL.set_material_instance_parent(mi, parent)
    return mi, path


def make_mi(name: str, parent, scalars: dict | None = None, vectors: dict | None = None, textures: dict | None = None):
    try:
        mi, path = ensure_mi(name, parent)
        for k, v in (textures or {}).items():
            if v is None:
                raise RuntimeError(f"texture for {name}.{k} is None")
            MEL.set_material_instance_texture_parameter_value(mi, k, v)
        for k, v in (scalars or {}).items():
            MEL.set_material_instance_scalar_parameter_value(mi, k, float(v))
        for k, v in (vectors or {}).items():
            vec = list(v) + [0.0] * (3 - len(v))
            MEL.set_material_instance_vector_parameter_value(mi, k, unreal.LinearColor(float(vec[0]), float(vec[1]), float(vec[2]), 1.0))
        MEL.update_material_instance(mi)
        if not EAL.save_loaded_asset(mi, False):
            error(f"Failed to save {path}")
        info = {"parent": parent.get_path_name().split(".")[0], "scalars": {k: float(v) for k, v in (scalars or {}).items()},
                "vectors": {k: list(v) for k, v in (vectors or {}).items()},
                "textures": {k: (v.get_path_name().split(".")[0] if v is not None else None) for k, v in (textures or {}).items()}}
        REPORT["instances"][path] = info
        return mi
    except Exception as exc:  # noqa: BLE001
        error(f"Building MI {name} failed: {exc}\n{traceback.format_exc()}")
        return None


def tex(path: str):
    return load_asset(path, unreal.Texture2D)


def ph_set(aid: str) -> dict:
    return {
        "D": tex(f"{PH_TEX_DIR}/{aid}/T_{aid}_D"),
        "N": tex(f"{PH_TEX_DIR}/{aid}/T_{aid}_N"),
        "ARM": tex(f"{PH_TEX_DIR}/{aid}/T_{aid}_ARM"),
        "H": tex(f"{PH_TEX_DIR}/{aid}/T_{aid}_H") if asset_exists(f"{PH_TEX_DIR}/{aid}/T_{aid}_H") else None,
    }


def acg_set(cid: str) -> dict:
    return {
        "D": tex(f"{ACG_TEX_DIR}/{cid}/T_{cid}_D"),
        "N": tex(f"{ACG_TEX_DIR}/{cid}/T_{cid}_N"),
        "ARM": tex(f"{ACG_TEX_DIR}/{cid}/T_{cid}_ARM"),
        "H": tex(f"{ACG_TEX_DIR}/{cid}/T_{cid}_H") if asset_exists(f"{ACG_TEX_DIR}/{cid}/T_{cid}_H") else None,
    }


def build_all_mis(mpc) -> dict:
    bark = load_asset(f"{MAT_DIR}/M_ExoTreeBark", unreal.Material)
    foliage = load_asset(f"{MAT_DIR}/M_ExoTreeFoliage", unreal.Material)
    grass = load_asset(f"{MAT_DIR}/M_ExoGrass", unreal.Material)
    grass_far = load_asset(f"{MAT_DIR}/M_ExoGrassFar", unreal.Material)
    flat_n = tex(f"{COMMON_TEX_DIR}/T_VegFlatNormal")
    arm_def = tex(f"{COMMON_TEX_DIR}/T_VegArmDefault")
    default_h = tex(f"{ACG_TEX_DIR}/Bark012/T_Bark012_H")

    def bark_mi(name, tset, tint, sway, height, tile, rscale=1.0, rbias=0.0, desat=0.0, aoalb=0.45, aos=0.8,
                bscale=1.0, nstr=1.15, dstr=0.85, dscale=3.5, relief=0.55, ivar=0.16,
                fstart=4000.0, fend=10000.0, fscale=1.0):
        return make_mi(name, bark,
                       textures={"BaseColorTex": tset["D"], "NormalTex": tset["N"], "ARMTex": tset["ARM"],
                                 "HeightTex": tset.get("H") or default_h},
                       vectors={"BaseColorTint": tint, "BarkTileUV": tile},
                       scalars={"SwayAmplitudeCm": sway, "HeightCm": height, "BarkTextureScale": bscale,
                                "RoughnessScale": rscale, "RoughnessBias": rbias, "Desaturation": desat,
                                "AOAlbedoStrength": aoalb, "AOStrength": aos,
                                "BarkNormalStrength": nstr, "BarkDetailStrength": dstr, "BarkDetailScale": dscale,
                                "BarkRelief": relief, "BarkInstanceVariation": ivar,
                                "WindFadeStartCm": fstart, "WindFadeEndCm": fend, "SwayFrequencyScale": fscale})

    # ---- Species bark instances (detail normal + height cavity/relief tuned per species texture).
    #      Wind: SwayAmplitudeCm is the small trunk/branch lean at strong gust (~4-6 cm at the top), slow, in
    #      phase with the foliage sway; far trees (WindFadeEndCm 100 m) are static.
    bark_mi("MI_Bark_spruce", ph_set("pine_bark"), (0.66, 0.63, 0.60), 3.8, 2400, (2.0, 14.0), desat=0.15,
            nstr=1.20, dstr=0.90, dscale=3.5, relief=0.60, ivar=0.16)
    bark_mi("MI_Bark_fir", acg_set("Bark014"), (0.88, 0.84, 0.80), 3.4, 1700, (2.0, 12.0), aos=0.85,
            nstr=1.20, dstr=0.85, dscale=3.5, relief=0.55, ivar=0.16)
    bark_mi("MI_Bark_pine", ph_set("pine_bark"), (1.00, 0.86, 0.72), 3.8, 2000, (2.0, 14.0), desat=0.05,
            nstr=1.25, dstr=0.95, dscale=3.5, relief=0.65, ivar=0.18)
    bark_mi("MI_Bark_birch", ph_set("bark_willow_02"), (1.06, 1.05, 1.00), 2.6, 1250, (2.0, 10.0), desat=0.1,
            nstr=1.05, dstr=0.60, dscale=4.0, relief=0.35, ivar=0.14)
    bark_mi("MI_Bark_oak", acg_set("Bark012"), (0.82, 0.78, 0.72), 4.5, 1550, (2.5, 12.0), desat=0.05,
            nstr=1.30, dstr=1.00, dscale=3.0, relief=0.72, ivar=0.16)
    bark_mi("MI_Bark_beech", ph_set("bark_brown_02"), (0.96, 0.94, 0.90), 3.8, 1700, (2.0, 12.0), desat=0.1,
            nstr=1.10, dstr=0.65, dscale=3.5, relief=0.42, ivar=0.15)
    # ---- Shrub woody stems (tiny lean), cut wood and debris (no wind: SwayAmplitudeCm = 0)
    bark_mi("MI_Bark_shrub", ph_set("bark_brown_02"), (0.72, 0.64, 0.54), 1.5, 100, (1.0, 1.5), aos=0.8, rbias=0.05,
            nstr=1.10, dstr=0.80, dscale=2.5, relief=0.50, ivar=0.15, fstart=2500.0, fend=8500.0)
    bark_mi("MI_CutWood", acg_set("Wood095"), (1.00, 0.90, 0.72), 0, 100, (1.5, 1.5), rscale=0.9, aos=0.4, aoalb=0.3,
            nstr=1.0, dstr=0.50, dscale=4.0, relief=0.30, ivar=0.05)
    bark_mi("MI_VegetationDebris", acg_set("Wood095"), (0.66, 0.53, 0.38), 0, 100, (2.5, 2.5), rscale=1.05, aos=0.7,
            nstr=1.0, dstr=0.65, dscale=3.0, relief=0.45, ivar=0.10)

    def foliage_mi(name, dtex, tint, sway, height, flamp, flfreq, opacity, rscale=0.8, rbias=0.0, aos=0.75,
                   subtint=(1.0, 1.10, 0.45), substr=0.85, ivar=0.18, top=0.16, nstr=1.0, aoalb=0.42, subao=0.6,
                   fstart=4000.0, fend=10000.0, fscale=1.0):
        return make_mi(name, foliage,
                       textures={"BaseColorTex": dtex, "NormalTex": flat_n, "ARMTex": arm_def},
                       vectors={"BaseColorTint": tint, "SubsurfaceTint": subtint, "UVScale": (1.0, 1.0, 1.0)},
                       scalars={"SwayAmplitudeCm": sway, "HeightCm": height, "FlutterAmplitudeCm": flamp,
                                "FlutterFrequency": flfreq, "OpacityMaskStrength": opacity,
                                "RoughnessScale": rscale, "RoughnessBias": rbias, "Desaturation": 0.0,
                                "AOAlbedoStrength": aoalb, "AOStrength": aos,
                                "SubsurfaceStrength": substr, "SubsurfaceAOStrength": subao,
                                "InstanceVariation": ivar, "TopLightBoost": top, "NormalStrength": nstr,
                                "WindFadeStartCm": fstart, "WindFadeEndCm": fend, "SwayFrequencyScale": fscale})

    def leaf_tex(name):
        return tex(f"{LEAF_TEX_DIR}/{name}")

    # ---- Tree foliage (procedural cards/rosettes, composed Poly Haven leaf/needle atlases; translucent two-sided
    #      foliage). Wind: SwayAmplitudeCm = max crown-tip sway in strong gust (14-19 cm -> worst-case tip offset
    #      19-27 cm, typical breeze ~9-12 cm; ~0.09 Hz slow sway), FlutterAmplitudeCm = max gentle leaf flutter
    #      (1.7-2.0 cm -> worst-case ~2.5-3.0 cm at strong gust, typical ~1 cm; FlutterFrequency 2.8-3.8 rad/s =
    #      0.45-0.6 Hz), WindFadeStartCm/EndCm = full inside 40 m, static beyond 100 m.
    foliage_mi("MI_Foliage_spruce", leaf_tex("T_Leaf_Spruce_D"), (0.90, 0.96, 0.94), 14, 2400, 1.7, 2.8, 1.0, 0.82,
               substr=0.55, subtint=(0.85, 1.05, 0.55), ivar=0.20, top=0.12)
    foliage_mi("MI_Foliage_fir", leaf_tex("T_Leaf_Fir_D"), (0.95, 1.00, 0.92), 13, 1700, 1.7, 2.8, 1.0, 0.82,
               substr=0.60, subtint=(0.90, 1.08, 0.50), ivar=0.20, top=0.12)
    foliage_mi("MI_Foliage_pine", leaf_tex("T_Leaf_Pine_D"), (0.95, 1.00, 0.90), 15, 2000, 1.9, 3.0, 1.0, 0.82,
               substr=0.60, subtint=(0.92, 1.06, 0.48), ivar=0.20, top=0.12)
    foliage_mi("MI_Foliage_birch", leaf_tex("T_Leaf_Birch_D"), (1.00, 1.02, 0.90), 18, 1250, 1.9, 3.4, 1.0, 0.72, 0.0, 0.65,
               substr=0.85, subtint=(1.05, 1.12, 0.35), ivar=0.22, top=0.18)
    foliage_mi("MI_Foliage_oak", leaf_tex("T_Leaf_Oak_D"), (0.94, 0.98, 0.90), 19, 1550, 2.0, 3.8, 1.0, 0.68,
               substr=0.80, subtint=(1.00, 1.10, 0.40), ivar=0.22, top=0.16)
    foliage_mi("MI_Foliage_beech", leaf_tex("T_Leaf_Beech_D"), (0.96, 1.00, 0.90), 18, 1700, 2.0, 3.6, 1.0, 0.68,
               substr=0.85, subtint=(1.02, 1.12, 0.38), ivar=0.22, top=0.16)

    # ---- Shrub foliage (real Poly Haven geometry leaves: opacity strength 0, no alpha cut-out; real normal maps
    #      so NormalStrength 1.15 steepens the leaf relief). Wind: gentle sway 6-11 cm, full inside 25 m, static
    #      beyond 85 m.
    def shrub_mi(name, aid, tint, sway, height, flamp, flfreq, rscale=0.95, aos=0.85,
                 subtint=(0.95, 1.08, 0.45), substr=0.65, ivar=0.20, top=0.10, nstr=1.15,
                 fstart=2500.0, fend=8500.0, fscale=1.0):
        s = ph_set(aid)
        return make_mi(name, foliage,
                       textures={"BaseColorTex": s["D"], "NormalTex": s["N"], "ARMTex": s["ARM"]},
                       vectors={"BaseColorTint": tint, "SubsurfaceTint": subtint, "UVScale": (1.0, 1.0, 1.0)},
                       scalars={"SwayAmplitudeCm": sway, "HeightCm": height, "FlutterAmplitudeCm": flamp,
                                "FlutterFrequency": flfreq, "OpacityMaskStrength": 0.0,
                                "RoughnessScale": rscale, "RoughnessBias": 0.0, "Desaturation": 0.0,
                                "AOAlbedoStrength": 0.35, "AOStrength": aos,
                                "SubsurfaceStrength": substr, "SubsurfaceAOStrength": 0.6,
                                "InstanceVariation": ivar, "TopLightBoost": top, "NormalStrength": nstr,
                                "WindFadeStartCm": fstart, "WindFadeEndCm": fend, "SwayFrequencyScale": fscale})

    shrub_mi("MI_Foliage_shrub_low", "shrub_03", (1.00, 1.02, 0.92), 7, 50, 1.3, 3.2)
    shrub_mi("MI_Foliage_shrub_low_1", "fern_02", (0.96, 1.02, 0.90), 6, 42, 1.2, 3.0)
    shrub_mi("MI_Foliage_shrub_thicket", "shrub_02", (0.96, 1.00, 0.90), 9, 120, 1.4, 3.2)
    shrub_mi("MI_Foliage_shrub_tall", "shrub_02", (0.92, 0.98, 0.86), 11, 175, 1.5, 3.0)
    shrub_mi("MI_Foliage_shrub_broad", "shrub_01", (1.00, 1.00, 0.95), 7, 40, 1.3, 3.0)
    shrub_mi("MI_Foliage_shrub_broad_1", "nettle_plant", (0.92, 1.00, 0.88), 8, 56, 1.3, 3.0)

    # ---- Grass instances (procedural Agent I clumps: VC.r = height 0..1, VC.g = per-blade phase,
    #      VC.b = colour/dryness variation; translucent two-sided foliage shading).
    #      Wind: BendAmplitudeCm = gentle tip bend in strong gust (20-28 cm), rolling wave ~0.13 Hz + soft
    #      flutter < 0.6 Hz; animate only near: full inside 11 m, static beyond 34 m.
    def grass_mi(name, dset, tint, height, bend, flamp, flfreq, rscale=0.9, var=0.22, aos=0.8,
                 subtint=(1.0, 1.06, 0.42), substr=0.9, ivar=0.20, rootdark=0.42, tipwarm=0.35, top=0.10,
                 nstr=1.0, aoalb=0.55, uv_tile=(1.0, 1.0), uv_off=(0.0, 0.0),
                 fstart=1100.0, fend=3400.0, fscale=1.0):
        return make_mi(name, grass,
                       textures={"BaseColorTex": dset["D"], "NormalTex": dset["N"], "ARMTex": dset["ARM"]},
                       vectors={"BaseColorTint": tint, "SubsurfaceTint": subtint,
                                "GrassUVTiling": uv_tile, "GrassUVOffset": uv_off},
                       scalars={"BendAmplitudeCm": bend, "HeightCm": height, "FlutterAmplitudeCm": flamp,
                                "FlutterFrequency": flfreq, "VariationStrength": var, "OpacityMaskStrength": 0.0,
                                "RoughnessScale": rscale, "RoughnessBias": 0.0, "Desaturation": 0.0,
                                "AOAlbedoStrength": aoalb, "AOStrength": aos, "SubsurfaceStrength": substr,
                                "InstanceVariation": ivar, "RootDarkening": rootdark, "TipWarmth": tipwarm,
                                "TopLightBoost": top, "NormalStrength": nstr,
                                "WindFadeStartCm": fstart, "WindFadeEndCm": fend, "SwayFrequencyScale": fscale})

    g_berm = ph_set("grass_bermuda_01")
    g_med = ph_set("grass_medium_02")
    g_dry = {"D": tex(f"{PH_TEX_DIR}/grass_medium_02/T_grass_medium_02_dry_D"), "N": g_med["N"], "ARM": g_med["ARM"]}

    # Tints calibrate the sampled opaque patch colours to lush green (meadow / tall) and golden straw (dry):
    # patch linear means are ~ (0.20, 0.22, 0.07) meadow, (0.27, 0.33, 0.12) tall, (0.46, 0.31, 0.19) dry.
    # (The material then applies per-blade/instance variation, root darkening, tip warmth and
    #  vertex shade/AO - mean final linear albedo lands around (0.12, 0.20, 0.04) meadow, (0.12, 0.22, 0.04)
    #  tall and (0.38, 0.27, 0.09) dry.)
    grass_mi("MI_Grass_grass_meadow", g_berm, (0.68, 1.15, 0.78), 48, 19, 2.0, 3.6, 0.9, 0.25, 0.8,
             (1.0, 1.08, 0.42), 0.95, 0.20, 0.45, 0.35, 0.10, 1.0, 0.55)
    grass_mi("MI_Grass_grass_tall", g_med, (0.52, 0.82, 0.46), 105, 26, 2.2, 3.4, 0.85, 0.20, 0.8,
             (1.0, 1.06, 0.40), 0.90, 0.20, 0.45, 0.40, 0.10, 1.0, 0.55)
    grass_mi("MI_Grass_grass_dry", g_dry, (0.95, 1.05, 0.68), 64, 20, 2.0, 3.6, 1.05, 0.22, 0.8,
             (1.05, 1.00, 0.50), 0.80, 0.18, 0.38, 0.30, 0.10, 1.0, 0.55)

    # ---- Far-LOD grass instances (cheap M_ExoGrassFar for the low-LOD grass HISM components; the runtime assigns
    #      /Game/Materials/Vegetation/MI_Grass_<meadow|tall|dry>_far by naming convention). They reuse the matching
    #      MI_Grass_grass_* base-colour texture, tint and opacity setting so far grass matches the near grass colour.
    for key in ("meadow", "tall", "dry"):
        near = REPORT["instances"].get(f"{MAT_DIR}/MI_Grass_grass_{key}", {})
        near_tex = (near.get("textures") or {}).get("BaseColorTex")
        near_tint = (near.get("vectors") or {}).get("BaseColorTint", [1.0, 1.0, 1.0])
        far_tex = load_asset(near_tex, unreal.Texture2D) if near_tex else None
        if far_tex is None:
            error(f"MI_Grass_{key}_far: near grass base colour texture missing ({near_tex})")
        make_mi(f"MI_Grass_{key}_far", grass_far,
                textures={"BaseColorTex": far_tex},
                vectors={"BaseColorTint": tuple(near_tint[:3])},
                scalars={"OpacityMaskStrength": 0.0, "Desaturation": 0.0, "AOAlbedoStrength": 0.55})

    # ---- Frostscape-native vegetation re-skinned with our calm-wind masters (Stage 2.5 round 5).
    #      Derived textures from the read-only Frostscape pack (make_frostscape_derived_textures.py):
    #      *_D = RGBA basecolor+opacity, *_N = normal, *_ARM = R:AO G:Roughness B:2=0; bark H = ORM.AO height proxy.
    #      UVScale (2,2) matches the pack's native U/V tiling (hemlock leaves U=V=2, ferns/bushes leaves 2, bark 5).
    def fs_tex(name):
        return tex(f"{FS_TEX_DIR}/{name}")

    # Hemlock bark: native bark set, 5x tiling, small slow lean (~4.5 cm) + fade 40->100 m.
    make_mi("MI_Bark_hemlock", bark,
            textures={"BaseColorTex": fs_tex("T_FS_HemlockBark_D"), "NormalTex": fs_tex("T_FS_HemlockBark_N"),
                      "ARMTex": fs_tex("T_FS_HemlockBark_ARM"), "HeightTex": fs_tex("T_FS_HemlockBark_H")},
            vectors={"BaseColorTint": (1.0, 0.98, 0.95), "BarkTileUV": (5.0, 5.0, 1.0)},
            scalars={"SwayAmplitudeCm": 4.0, "HeightCm": 2100.0, "BarkTextureScale": 1.0, "RoughnessScale": 1.0,
                     "RoughnessBias": 0.0, "Desaturation": 0.0, "AOAlbedoStrength": 0.45, "AOStrength": 0.8,
                     "BarkNormalStrength": 1.15, "BarkDetailStrength": 0.5, "BarkDetailScale": 0.8, "BarkRelief": 0.45,
                     "BarkInstanceVariation": 0.14, "WindFadeStartCm": 4000.0, "WindFadeEndCm": 10000.0,
                     "SwayFrequencyScale": 1.0})
    # Bush woody stems (same hemlock bark textures, tiny shrub lean, fade 25->85 m).
    make_mi("MI_Bark_bush", bark,
            textures={"BaseColorTex": fs_tex("T_FS_HemlockBark_D"), "NormalTex": fs_tex("T_FS_HemlockBark_N"),
                      "ARMTex": fs_tex("T_FS_HemlockBark_ARM"), "HeightTex": fs_tex("T_FS_HemlockBark_H")},
            vectors={"BaseColorTint": (0.95, 0.93, 0.88), "BarkTileUV": (5.0, 5.0, 1.0)},
            scalars={"SwayAmplitudeCm": 1.5, "HeightCm": 190.0, "BarkTextureScale": 1.0, "RoughnessScale": 1.0,
                     "RoughnessBias": 0.0, "Desaturation": 0.0, "AOAlbedoStrength": 0.45, "AOStrength": 0.8,
                     "BarkNormalStrength": 1.15, "BarkDetailStrength": 0.4, "BarkDetailScale": 0.8, "BarkRelief": 0.35,
                     "BarkInstanceVariation": 0.14, "WindFadeStartCm": 2500.0, "WindFadeEndCm": 8500.0,
                     "SwayFrequencyScale": 1.0})
    # Hemlock leaves: derived Atlas RGBA, tree wind (sway 15 cm, flutter 1.8 cm / 2.8 rad/s, fade 40->100 m).
    make_mi("MI_Foliage_hemlock", foliage,
            textures={"BaseColorTex": fs_tex("T_FS_HemlockLeaves_D"), "NormalTex": fs_tex("T_FS_HemlockLeaves_N"),
                      "ARMTex": fs_tex("T_FS_HemlockLeaves_ARM")},
            vectors={"BaseColorTint": (1.0, 1.0, 1.0), "SubsurfaceTint": (0.86, 1.05, 0.55), "UVScale": (2.0, 2.0, 1.0)},
            scalars={"SwayAmplitudeCm": 15.0, "HeightCm": 2100.0, "FlutterAmplitudeCm": 1.8, "FlutterFrequency": 2.8,
                     "OpacityMaskStrength": 1.0, "RoughnessScale": 1.0, "RoughnessBias": 0.0, "Desaturation": 0.0,
                     "AOAlbedoStrength": 0.42, "AOStrength": 0.8, "SubsurfaceStrength": 0.55, "SubsurfaceAOStrength": 0.6,
                     "InstanceVariation": 0.20, "TopLightBoost": 0.12, "NormalStrength": 1.3,
                     "WindFadeStartCm": 4000.0, "WindFadeEndCm": 10000.0, "SwayFrequencyScale": 1.0})
    # Ferns / bushes leaves: derived VegAtlas RGBA, shrub wind (fade 25->85 m).
    make_mi("MI_Foliage_fern", foliage,
            textures={"BaseColorTex": fs_tex("T_FS_VegAtlas_D"), "NormalTex": fs_tex("T_FS_VegAtlas_N"),
                      "ARMTex": fs_tex("T_FS_VegAtlas_ARM")},
            vectors={"BaseColorTint": (1.0, 1.02, 0.94), "SubsurfaceTint": (0.95, 1.08, 0.45), "UVScale": (2.0, 2.0, 1.0)},
            scalars={"SwayAmplitudeCm": 8.0, "HeightCm": 55.0, "FlutterAmplitudeCm": 1.4, "FlutterFrequency": 3.2,
                     "OpacityMaskStrength": 1.0, "RoughnessScale": 1.0, "RoughnessBias": 0.0, "Desaturation": 0.0,
                     "AOAlbedoStrength": 0.35, "AOStrength": 0.85, "SubsurfaceStrength": 0.65, "SubsurfaceAOStrength": 0.6,
                     "InstanceVariation": 0.20, "TopLightBoost": 0.10, "NormalStrength": 1.2,
                     "WindFadeStartCm": 2500.0, "WindFadeEndCm": 8500.0, "SwayFrequencyScale": 1.0})
    make_mi("MI_Foliage_bush", foliage,
            textures={"BaseColorTex": fs_tex("T_FS_VegAtlas_D"), "NormalTex": fs_tex("T_FS_VegAtlas_N"),
                      "ARMTex": fs_tex("T_FS_VegAtlas_ARM")},
            vectors={"BaseColorTint": (0.90, 0.93, 0.85), "SubsurfaceTint": (0.95, 1.08, 0.45), "UVScale": (2.0, 2.0, 1.0)},
            scalars={"SwayAmplitudeCm": 10.0, "HeightCm": 185.0, "FlutterAmplitudeCm": 1.5, "FlutterFrequency": 3.0,
                     "OpacityMaskStrength": 1.0, "RoughnessScale": 1.0, "RoughnessBias": 0.0, "Desaturation": 0.0,
                     "AOAlbedoStrength": 0.35, "AOStrength": 0.85, "SubsurfaceStrength": 0.65, "SubsurfaceAOStrength": 0.6,
                     "InstanceVariation": 0.20, "TopLightBoost": 0.10, "NormalStrength": 1.2,
                     "WindFadeStartCm": 2500.0, "WindFadeEndCm": 8500.0, "SwayFrequencyScale": 1.0})

    log(f"Built {len(REPORT['instances'])} material instances")
    return {"trees": {k: {"bark": f"{MAT_DIR}/MI_Bark_{k}", "foliage": f"{MAT_DIR}/MI_Foliage_{k}"}
                      for k in ("spruce", "fir", "pine", "birch", "oak", "beech")}}

# ===========================================================================
# 5. Meshes
# ===========================================================================

TREE_KEYS = ["spruce", "fir", "pine", "birch", "oak", "beech"]
BROADLEAF_NANITE_KEYS = ("birch", "oak", "beech")   # imported procedural trees with Nanite enabled (detailed + lod)
SHRUB_KEYS = ["shrub_low", "shrub_thicket", "shrub_tall", "shrub_broad"]
GRASS_KEYS = ["grass_meadow", "grass_tall", "grass_dry"]
TREE_VARIANTS = 2   # variants 0..1 (driver/Runtime clamps to manifest array length)
SHRUB_VARIANTS = 2
GRASS_VARIANTS = 2


def mesh_asset_path(name: str) -> str:
    return f"{MESH_DIR}/{name}.{name}"


def choose_slot_material(spec: dict, slot_name: str, slot_index: int, slot_count: int) -> str | None:
    """Assigns our wind-enabled MIs to imported material slots by name heuristics."""
    n = (slot_name or "").lower()
    kind = spec["kind"]
    if "head" in n or "metal" in n or "blade" in n and kind == "axe":
        return spec.get("head")
    if any(k in n for k in ("bark", "trunk", "wood", "branch", "stem")) and "handle" not in n:
        return spec.get("bark") or spec.get("foliage")
    if any(k in n for k in ("leaf", "leaves", "twig", "needle", "frond", "foliage", "grass")):
        return spec.get("foliage")
    if kind in ("shrub", "grass"):
        return spec.get("foliage")
    if kind == "axe":
        return spec.get("handle") if slot_index == 0 else spec.get("head")
    if kind == "tree":
        if slot_index == 0:
            return spec.get("bark")
        return spec.get("foliage")
    return spec.get("foliage")


def import_static_mesh(name: str, src: Path) -> "unreal.StaticMesh":
    staging = f"{MESH_DIR}/_staging"
    if not src.is_file():
        raise RuntimeError(f"source mesh missing: {src}")
    EAL.make_directory(MESH_DIR)
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", str(src))
    task.set_editor_property("destination_path", staging)
    task.set_editor_property("destination_name", name)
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
    final_path = f"{MESH_DIR}/{name}"
    if asset_exists(final_path):
        if not EAL.delete_asset(final_path):
            raise RuntimeError(f"Could not delete existing {final_path} before re-import")
    if not EAL.rename_asset(old_path, final_path):
        raise RuntimeError(f"rename_asset failed: {old_path} -> {final_path}")
    # Remove staging leftovers (imported placeholder materials / textures / folders).
    try:
        if EAL.does_directory_exist(f"{staging}/{name}"):
            EAL.delete_directory(f"{staging}/{name}")
    except Exception as exc:
        warn(f"{name}: staging cleanup: {exc}")
    mesh = load_asset(final_path, unreal.StaticMesh)
    return mesh


def _apply_nanite(mesh, name: str, want: bool) -> dict:
    """Sets Nanite on/off and (re)builds Nanite render data through the editor subsystem when needed.
    Returns {'before': bool|None, 'mode': str|None}."""
    res = {"before": None, "mode": None}
    try:
        ns = mesh.get_editor_property("nanite_settings")
        was = bool(ns.enabled)
        res["before"] = was
        data_ok = True
        if want:
            try:
                data_ok = bool(mesh.has_valid_nanite_data())
            except Exception:
                data_ok = True
        if was != want or (want and not data_ok):
            ns.enabled = want
            applied = False
            try:
                import warnings as _warnings
                sub = None
                with _warnings.catch_warnings():
                    # In the headless commandlet StaticMeshEditorSubsystem is not instantiated; that emits a
                    # Python RuntimeWarning before returning None -> silence it and use the property fallback.
                    _warnings.simplefilter("ignore")
                    sub = unreal.get_editor_subsystem(unreal.StaticMeshEditorSubsystem)
                if sub is not None:
                    sub.set_nanite_settings(mesh, ns, True)   # apply_changes=True rebuilds the Nanite data
                    applied = True
                    res["mode"] = "StaticMeshEditorSubsystem.set_nanite_settings(apply=True)"
            except Exception as exc:  # noqa: BLE001
                warn(f"{name}: StaticMeshEditorSubsystem.set_nanite_settings failed ({exc}); falling back to property set")
            if not applied:
                mesh.set_editor_property("nanite_settings", ns)
                mesh.modify()
                try:
                    mesh.post_edit_change()   # best-effort render-data refresh (ignored if unavailable)
                except Exception:
                    pass
                res["mode"] = "set_editor_property(nanite_settings)"
        else:
            res["mode"] = "unchanged"
    except Exception as exc:  # noqa: BLE001
        warn(f"{name}: nanite_settings update failed: {exc}")
    return res


def finalize_mesh(name: str, spec: dict, mesh) -> dict:
    """Assigns MIs, sets Nanite (on for broadleaf procedural trees, off otherwise), strips collision, saves and measures."""
    # --- materials
    slots = []
    mi_cache = {}
    mats = list(mesh.static_materials or [])
    for i, sm in enumerate(mats):
        slot_name = str(getattr(sm, "material_slot_name", "") or getattr(sm, "imported_material_slot_name", ""))
        mi_path = choose_slot_material(spec, slot_name, i, len(mats))
        if not mi_path:
            error(f"{name}: no material mapping for slot {i} '{slot_name}'")
            slots.append({"slot": slot_name, "mi": None})
            continue
        mi = mi_cache.get(mi_path)
        if mi is None:
            mi = load_asset(mi_path, unreal.MaterialInstanceConstant)
            mi_cache[mi_path] = mi
        mesh.set_material(i, mi)
        slots.append({"slot": slot_name, "mi": mi_path})
    # --- Nanite: enabled on the imported procedural broadleaf trees (Agent I volumetric crowns; masked + WPO
    #     materials are supported by Nanite in UE 5.9); off on conifers, shrubs, grass and the axe.
    want_nanite = bool(spec.get("nanite", False))
    nan = _apply_nanite(mesh, name, want_nanite)
    nanite_before = nan["before"]
    # --- collision: strip everything, vegetation visuals never collide
    try:
        ESL.remove_collisions(mesh)
    except Exception as exc:
        warn(f"{name}: remove_collisions: {exc}")
    # --- save
    if not EAL.save_loaded_asset(mesh, False):
        raise RuntimeError(f"failed to save {name}")
    # --- measure
    bb = mesh.get_bounding_box()
    min_z = float(bb.min.z)
    max_z = float(bb.max.z)
    ground_offset = 0.0 if abs(min_z) <= 0.05 else round(-min_z, 2)
    info = {
        "asset": name,
        "path": mesh_asset_path(name),
        "kind": spec["kind"],
        "species": spec.get("species"),
        "variant": spec.get("variant"),
        "low": bool(spec.get("low", False)),
        "source": str(spec["src"]),
        "source_origin": spec.get("origin", ""),
        "ground_offset_cm": ground_offset,
        "bounds_cm": {"min": [round(float(bb.min.x), 2), round(float(bb.min.y), 2), round(float(bb.min.z), 2)],
                      "max": [round(float(bb.max.x), 2), round(float(bb.max.y), 2), round(float(bb.max.z), 2)],
                      "size": [round(float(bb.max.x - bb.min.x), 1), round(float(bb.max.y - bb.min.y), 1), round(float(bb.max.z - bb.min.z), 1)]},
        "slots": slots,
        "nanite_was_enabled": nanite_before,
        "nanite_requested": want_nanite,
        "nanite_mode": nan["mode"],
    }
    # post-save readback of nanite flag (+ Nanite data sanity)
    try:
        info["nanite_enabled"] = bool(mesh.get_editor_property("nanite_settings").enabled)
    except Exception:
        info["nanite_enabled"] = None
    if info.get("nanite_enabled"):
        try:
            info["nanite_valid_data"] = bool(mesh.has_valid_nanite_data())
            info["nanite_triangles"] = int(mesh.get_num_nanite_triangles())
            info["nanite_vertices"] = int(mesh.get_num_nanite_vertices())
        except Exception as exc:  # noqa: BLE001
            info["nanite_data_probe"] = f"unavailable: {exc}"
    # safety net: never ship an asset whose Nanite state does not match the request / has no Nanite data
    bad = info.get("nanite_enabled") != want_nanite or (want_nanite and info.get("nanite_valid_data") is False)
    if bad:
        if want_nanite:
            warn(f"{name}: Nanite enable did not stick/validate (enabled={info.get('nanite_enabled')}, "
                 f"valid_data={info.get('nanite_valid_data')}); reverting to Nanite disabled")
            try:
                ns2 = mesh.get_editor_property("nanite_settings")
                ns2.enabled = False
                mesh.set_editor_property("nanite_settings", ns2)
                mesh.modify()
                EAL.save_loaded_asset(mesh, False)
                info["nanite_enabled"] = bool(mesh.get_editor_property("nanite_settings").enabled)
                info["nanite_reverted_to_disabled"] = True
            except Exception as exc:  # noqa: BLE001
                error(f"{name}: Nanite revert failed: {exc}")
        else:
            warn(f"{name}: Nanite disable did not stick (enabled={info.get('nanite_enabled')})")
    return info


def build_mesh_specs() -> list[dict]:
    specs: list[dict] = []
    # ---- Trees: Agent I procedural glTFs (Bark + Foliage slots).
    # Nanite is enabled on the broadleaf trees (birch/oak/beech, detailed + lod); conifers stay Nanite-off
    # (they are served by the Frostscape Nanite hemlocks in the manifest; imported ones are fallbacks).
    for key in TREE_KEYS:
        want_nanite = key in BROADLEAF_NANITE_KEYS
        for v in range(TREE_VARIANTS):
            n = f"SM_Tree_{key}_{v}"
            specs.append({"name": n, "src": f"Generated/{n}.gltf", "kind": "tree", "species": key, "variant": v, "low": False,
                          "origin": "Poly Haven CC0 leaf/bark textures on Agent I procedural glTF (procedural)",
                          "nanite": want_nanite,
                          "bark": f"{MAT_DIR}/MI_Bark_{key}", "foliage": f"{MAT_DIR}/MI_Foliage_{key}"})
        n = f"SM_Tree_{key}_lod"
        specs.append({"name": n, "src": f"Generated/{n}.gltf", "kind": "tree", "species": key, "variant": 0, "low": True,
                      "origin": "Agent I procedural low-LOD glTF",
                      "nanite": want_nanite,
                      "bark": f"{MAT_DIR}/MI_Bark_{key}", "foliage": f"{MAT_DIR}/MI_Foliage_{key}"})
    # ---- Shrubs: Poly Haven prepared GLBs
    shrub_map = {
        "shrub_low": [("SM_Shrub_shrub_low_0", "MI_Foliage_shrub_low"), ("SM_Shrub_shrub_low_1", "MI_Foliage_shrub_low_1")],
        "shrub_thicket": [("SM_Shrub_shrub_thicket_0", "MI_Foliage_shrub_thicket"), ("SM_Shrub_shrub_thicket_1", "MI_Foliage_shrub_thicket")],
        "shrub_tall": [("SM_Shrub_shrub_tall_0", "MI_Foliage_shrub_tall"), ("SM_Shrub_shrub_tall_1", "MI_Foliage_shrub_tall")],
        "shrub_broad": [("SM_Shrub_shrub_broad_0", "MI_Foliage_shrub_broad"), ("SM_Shrub_shrub_broad_1", "MI_Foliage_shrub_broad_1")],
    }
    shrub_lod_mi = {"shrub_low": "MI_Foliage_shrub_low", "shrub_thicket": "MI_Foliage_shrub_thicket",
                    "shrub_tall": "MI_Foliage_shrub_tall", "shrub_broad": "MI_Foliage_shrub_broad"}
    for key in SHRUB_KEYS:
        for v, (n, mi) in enumerate(shrub_map[key]):
            specs.append({"name": n, "src": f"Prepared/{n}.glb", "kind": "shrub", "species": key, "variant": v, "low": False,
                          "origin": "Poly Haven CC0 scan (prepared: merged clump + vertex colors)",
                          "foliage": f"{MAT_DIR}/{mi}"})
        n = f"SM_Shrub_{key}_lod"
        specs.append({"name": n, "src": f"Prepared/{n}.glb", "kind": "shrub", "species": key, "variant": 0, "low": True,
                      "origin": "Poly Haven CC0 scan (prepared low LOD, decimated)",
                      "foliage": f"{MAT_DIR}/{shrub_lod_mi[key]}"})
    # ---- Grass: Agent I procedural light clump glTFs (Generated/, 1 Foliage slot; textured by MI_Grass_*)
    grass_map = {
        "grass_meadow": "MI_Grass_grass_meadow",
        "grass_tall": "MI_Grass_grass_tall",
        "grass_dry": "MI_Grass_grass_dry",
    }
    for key in GRASS_KEYS:
        mi = grass_map[key]
        for v in range(GRASS_VARIANTS):
            n = f"SM_Grass_{key}_{v}"
            specs.append({"name": n, "src": f"Generated/{n}.gltf", "kind": "grass", "species": key, "variant": v, "low": False,
                          "origin": "Agent I procedural CC0 grass clump glTF (Generated/; vertex-colour masks + blade UVs)",
                          "foliage": f"{MAT_DIR}/{mi}"})
        n = f"SM_Grass_{key}_lod"
        specs.append({"name": n, "src": f"Generated/{n}.gltf", "kind": "grass", "species": key, "variant": 0, "low": True,
                      "origin": "Agent I procedural CC0 grass clump glTF low LOD (Generated/)",
                      "foliage": f"{MAT_DIR}/{mi}"})
    # ---- Axe: Agent I glTF
    head_mat = "/Game/Materials/MI_iron"   # Stage 1 metal instance (read-only reuse) for the axe head
    if not asset_exists(head_mat):
        head_mat = f"{MAT_DIR}/MI_VegetationDebris"
    specs.append({"name": "SM_Axe", "src": "Generated/SM_Axe.gltf", "kind": "axe", "species": "axe", "variant": 0, "low": False,
                  "origin": "Agent I procedural glTF; Handle -> MI_CutWood, AxeHead -> " + head_mat.rsplit("/", 1)[-1],
                  "handle": f"{MAT_DIR}/MI_CutWood", "head": head_mat, "bark": f"{MAT_DIR}/MI_CutWood", "foliage": head_mat})
    return specs


def _sha1(path: Path) -> str:
    import hashlib
    h = hashlib.sha1()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_generated_manifest(src_root: Path) -> dict:
    """Agent I's machine-readable description of Generated/ (assets, heights, triangle counts, species)."""
    p = src_root / "Generated" / "manifest_generated.json"
    if not p.is_file():
        warn(f"Generated manifest missing: {p} (height cross-check skipped)")
        return {}
    try:
        d = json.loads(p.read_text(encoding="utf-8"))
        return d if isinstance(d, dict) else {}
    except Exception as exc:  # noqa: BLE001
        warn(f"Generated manifest parse error: {exc}")
        return {}


def import_all_meshes(src_root: Path, prev_report: dict | None = None, force: bool = False) -> dict[str, dict]:
    """Imports (or reuses) every mesh. A mesh is re-imported only when its source file hash changed
    (or --force / EXOWORLD_VEG_REIMPORT=1); unchanged meshes are loaded and re-finalized (materials,
    Nanite off, collision stripped, bounds re-measured) which keeps re-runs fast and idempotent."""
    meshes: dict[str, dict] = {}
    prev_meshes = (prev_report or {}).get("meshes", {}) if isinstance(prev_report, dict) else {}
    gen_manifest = load_generated_manifest(src_root)
    gen_assets = {a.get("asset"): a for a in (gen_manifest.get("assets") or []) if isinstance(a, dict)}
    specs = build_mesh_specs()
    t0 = time.time()
    reused = 0
    for spec in specs:
        name = spec["name"]
        src = src_root / spec["src"]
        prev = prev_meshes.get(name)
        try:
            sha = _sha1(src) if src.is_file() else ""
            if (not force) and asset_exists(mesh_asset_path(name)) and prev and prev.get("source_sha1") == sha and sha:
                mesh = load_asset(mesh_asset_path(name), unreal.StaticMesh)
                info = finalize_mesh(name, spec, mesh)
                info["source_sha1"] = sha
                info["reused_import"] = True
                reused += 1
            else:
                mesh = import_static_mesh(name, src)
                info = finalize_mesh(name, spec, mesh)
                info["source_sha1"] = sha
                info["reused_import"] = False
            # Cross-check measured bounds against Agent I's manifest_generated.json (heights/scales source of truth).
            # Only Generated/ meshes are described by that manifest (Prepared Poly Haven shrubs are not).
            ga = gen_assets.get(name) if str(spec["src"]).startswith("Generated/") else None
            if ga:
                exp_h = float(ga.get("height_cm_ue") or 0.0)
                meas_h = float(info["bounds_cm"]["size"][2])
                info["generated_manifest"] = {"height_cm_ue": exp_h, "triangles_total": ga.get("triangles_total"),
                                              "triangles": ga.get("triangles"), "category": ga.get("category")}
                if exp_h > 0 and abs(meas_h - exp_h) > max(5.0, 0.06 * exp_h):
                    warn(f"{name}: measured height {meas_h:.1f} cm differs from Generated manifest {exp_h:.1f} cm")
                try:
                    info["triangles_ue"] = int(mesh.get_num_triangles(0))
                except Exception:
                    pass
            meshes[name] = info
            sz = info["bounds_cm"]["size"]
            log(f"mesh {name:<28} {'(reused) ' if info['reused_import'] else ''}size {sz[0]:>7.1f} x {sz[1]:>7.1f} x {sz[2]:>7.1f} cm  offset {info['ground_offset_cm']:+.2f}  "
                f"nanite {info.get('nanite_enabled')}  slots {[(s['slot'], (s['mi'] or '').rsplit('/', 1)[-1]) for s in info['slots']]}")
        except Exception as exc:  # noqa: BLE001
            error(f"mesh {name} import failed: {exc}\n{traceback.format_exc()}")
    try:
        if EAL.does_directory_exist(f"{MESH_DIR}/_staging"):
            EAL.delete_directory(f"{MESH_DIR}/_staging")
    except Exception:
        pass
    log(f"Imported/finalized {len(meshes)}/{len(specs)} meshes (reused imports: {reused}) in {time.time() - t0:.1f}s")
    return meshes


# ===========================================================================
# 6. Render manifest
# ===========================================================================

# Frostscape pack (Content/Frostscape, read-only, owned by the user): native Nanite meshes with their own
# masters/MIs (MPC_GlobalWind + MPC_Season). They are referenced directly in render_manifest.json with an
# optional uniform "scale" that normalises the source mesh height to our species nominal height.
FROST_MESH_DIR = "/Game/Frostscape/Meshes"
FROST_TREE_MESHES = {
    "spruce": {"detailed": ["SM_Hemlock_E", "SM_Hemlock_B"], "low": ["SM_Hemlock_E"]},
    "fir": {"detailed": ["SM_Hemlock_A", "SM_Hemlock_C"], "low": ["SM_Hemlock_A"]},
    "pine": {"detailed": ["SM_Hemlock_F", "SM_Hemlock_D"], "low": ["SM_Hemlock_F"]},
    # birch / oak / beech intentionally absent -> Agent I procedural Generated/SM_Tree_* (our materials)
}
FROST_SHRUB_MESHES = {
    "shrub_low": {"detailed": ["SM_Fern_A", "SM_Fern_B"], "low": ["SM_Fern_C"]},
    "shrub_thicket": {"detailed": ["SM_Bush_A", "SM_Bush_C"], "low": ["SM_Bush_A"]},
    "shrub_tall": {"detailed": ["SM_Bush_B", "SM_Bush_D"], "low": ["SM_Bush_B"]},
    "shrub_broad": {"detailed": ["SM_Bush_D", "SM_Bush_C"], "low": ["SM_Bush_D"]},
}
# Grass (Stage 2.5 round 4): OUR imported procedural grass clumps
# (Generated/SM_Grass_grass_{meadow,tall,dry}_{0,1,lod}.gltf, 86-173 tris detailed / 30-39 tris lod) with our
# M_ExoGrass material (slow rolling meadow wave ~0.13 Hz + soft flutter < 0.6 Hz, player push, near-only WPO fade
# 11 -> 34 m, two-sided foliage). The Frostscape SM_Grass_A/B native Pivot Painter 2.0 grass twitched as fast as
# the hemlocks (same MPC_GlobalWind system) and is no longer referenced by the manifest (still imported as
# fallback). Uniform "scale" normalises each grass mesh height to the species nominal height (~0.89-1.19).
PROC_GRASS_MESHES = {
    "grass_meadow": ("SM_Grass_grass_meadow_0", "SM_Grass_grass_meadow_1", "SM_Grass_grass_meadow_lod"),
    "grass_tall": ("SM_Grass_grass_tall_0", "SM_Grass_grass_tall_1", "SM_Grass_grass_tall_lod"),
    "grass_dry": ("SM_Grass_grass_dry_0", "SM_Grass_grass_dry_1", "SM_Grass_grass_dry_lod"),
}


def _frost_entry(mesh_name: str, nominal_cm: float, override_scale: float | None):
    """Read-only measurement of one Frostscape mesh -> (manifest entry, report info)."""
    asset_path = f"{FROST_MESH_DIR}/{mesh_name}"
    mesh = load_asset(asset_path, unreal.StaticMesh)
    bb = mesh.get_bounding_box()
    min_z = float(bb.min.z)
    height = float(bb.max.z - bb.min.z)
    # Frostscape pack contract: meshes are authored with their base at Z=0 -> ground_offset_cm = 0.0.
    # (Measured min.z is still recorded: a few pack meshes carry geometry/pivot below Z=0, e.g. SM_Hemlock_B.)
    ground_offset = 0.0
    scale = float(override_scale) if override_scale is not None else round(nominal_cm / max(height, 1.0), 3)
    slots = []
    try:
        for sm in list(mesh.static_materials or []):
            mi = sm.material_interface
            slots.append({"slot": str(sm.material_slot_name), "mi": mi.get_path_name().split(".")[0] if mi else None})
    except Exception as exc:  # noqa: BLE001
        warn(f"Frostscape {mesh_name}: could not read material slots: {exc}")
    if abs(min_z) > 10.0:
        log(f"note: Frostscape {mesh_name} measured bounds min.z = {min_z:.2f} cm below the pivot "
            f"(pack mesh, read-only); manifest ground_offset_cm stays 0.0 per the pack contract")
    entry = {"mesh": f"{asset_path}.{mesh_name}", "ground_offset_cm": ground_offset, "scale": scale}
    info = {"mesh": mesh_name, "asset": asset_path, "source": "Frostscape (native)",
            "size_cm": [round(float(bb.max.x - bb.min.x), 1), round(float(bb.max.y - bb.min.y), 1), round(height, 1)],
            "measured_min_z_cm": round(min_z, 2), "nominal_cm": round(nominal_cm, 1), "scale": scale,
            "ground_offset_cm": ground_offset, "slots": slots}
    return entry, info


def build_manifest(meshes: dict[str, dict], gen_manifest: dict | None = None) -> dict:
    species_meta = (gen_manifest or {}).get("species") or {}

    def nominal(key: str, default: float = 100.0) -> float:
        m = species_meta.get(key) or {}
        try:
            if m.get("nominal_height_cm_ue"):
                return float(m["nominal_height_cm_ue"])
            return float(m.get("nominal_height_m", default / 100.0)) * 100.0
        except Exception:
            return default

    def proc_entry(name: str):
        if name not in meshes:
            return None
        return {"mesh": meshes[name]["path"], "ground_offset_cm": float(meshes[name]["ground_offset_cm"])}

    def proc_block(prefix: str, key: str, variants: int):
        detailed = [e for e in (proc_entry(f"{prefix}{key}_{v}") for v in range(variants)) if e is not None]
        low = [e for e in (proc_entry(f"{prefix}{key}_lod"),) if e is not None]
        return detailed, low

    frost_report = {}

    def frost_block(section: str, key: str, prefix: str, variants: int, mapping: dict):
        """Frostscape entries for one species; falls back to the procedural entries if a Frostscape asset is missing."""
        nom = nominal(key)
        try:
            detailed, low, infos = [], [], []
            for i, ent in enumerate(mapping["detailed"]):
                mesh_name, ov = (ent if isinstance(ent, tuple) else (ent, None))
                e, info = _frost_entry(mesh_name, nom, ov)
                detailed.append(e)
                infos.append(dict(info, role=f"detailed[{i}]"))
            for i, ent in enumerate(mapping["low"]):
                mesh_name, ov = (ent if isinstance(ent, tuple) else (ent, None))
                e, info = _frost_entry(mesh_name, nom, ov)
                low.append(e)
                infos.append(dict(info, role=f"low[{i}]"))
            frost_report[f"{section}.{key}"] = {"nominal_cm": round(nom, 1), "entries": infos}
            return detailed, low
        except Exception as exc:  # noqa: BLE001
            warn(f"Frostscape mapping for {section}.{key} unavailable ({exc}); using procedural meshes")
            return proc_block(prefix, key, variants)

    proc_report = {}

    def proc_scaled_entry(mesh_name: str, nominal_cm: float, role: str):
        """Manifest entry for one of our imported procedural meshes, with a uniform scale normalising its height
        to the species nominal height (procedural grass clumps; 0.89-1.19x)."""
        if mesh_name not in meshes:
            return None
        m = meshes[mesh_name]
        height = max(float(m["bounds_cm"]["size"][2]), 1.0)
        scale = round(nominal_cm / height, 3)
        proc_report.setdefault(mesh_name, []).append({
            "role": role, "nominal_cm": round(nominal_cm, 1), "height_cm": round(height, 2), "scale": scale,
            "ground_offset_cm": float(m["ground_offset_cm"]), "material": (m["slots"][0]["mi"] if m.get("slots") else None)})
        return {"mesh": m["path"], "ground_offset_cm": float(m["ground_offset_cm"]), "scale": scale}

    manifest = {"version": 1, "trees": {}, "shrubs": {}, "grass": {}}
    for key in TREE_KEYS:
        if key in FROST_TREE_MESHES:
            det, low = frost_block("trees", key, "SM_Tree_", TREE_VARIANTS, FROST_TREE_MESHES[key])
        else:
            det, low = proc_block("SM_Tree_", key, TREE_VARIANTS)
        if det or low:
            manifest["trees"][key] = {"detailed": det, "low": low}
    for key in SHRUB_KEYS:
        det, low = frost_block("shrubs", key, "SM_Shrub_", SHRUB_VARIANTS, FROST_SHRUB_MESHES[key])
        if det or low:
            manifest["shrubs"][key] = {"detailed": det, "low": low}
    # Grass: our procedural grass clumps (M_ExoGrass, calm slow wind + near-only fade); scaled to species nominal height.
    for key in GRASS_KEYS:
        nom = nominal(key)
        m0, m1, ml = PROC_GRASS_MESHES[key]
        det = [e for e in (proc_scaled_entry(m0, nom, "detailed[0]"), proc_scaled_entry(m1, nom, "detailed[1]")) if e is not None]
        low = [e for e in (proc_scaled_entry(ml, nom, "low[0]"),) if e is not None]
        if det or low:
            manifest["grass"][key] = {"detailed": det, "low": low}
        if len(det) < 2 or len(low) < 1:
            warn(f"procedural grass meshes missing for {key}: detailed={len(det)} low={len(low)}")
    REPORT["manifest_mapping"] = frost_report
    REPORT["manifest_procedural_grass"] = proc_report
    return manifest


def write_manifest(manifest: dict) -> Path:
    content_dir = Path(unreal.Paths.project_content_dir())
    veg_dir = content_dir / "Vegetation"
    veg_dir.mkdir(parents=True, exist_ok=True)
    path = veg_dir / "render_manifest.json"
    path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return path


# ===========================================================================
# 7. Audio
# ===========================================================================

def import_all_sounds(src_root: Path) -> list[dict]:
    audio_dir = src_root / "Audio"
    EAL.make_directory(AUDIO_DIR)
    out = []
    if not audio_dir.is_dir():
        error(f"Audio source dir missing: {audio_dir}")
        return out
    for wav in sorted(audio_dir.glob("*.wav")):
        name = wav.stem
        try:
            task = unreal.AssetImportTask()
            task.set_editor_property("filename", str(wav))
            task.set_editor_property("destination_path", AUDIO_DIR)
            task.set_editor_property("destination_name", name)
            task.set_editor_property("automated", True)
            task.set_editor_property("replace_existing", True)
            task.set_editor_property("replace_existing_settings", True)
            task.set_editor_property("save", False)
            try:
                task.set_editor_property("async_", False)
            except Exception:
                pass
            ASSET_TOOLS.import_asset_tasks([task])
            sw = load_asset(f"{AUDIO_DIR}/{name}", unreal.SoundWave)
            if not EAL.save_loaded_asset(sw, False):
                raise RuntimeError("save failed")
            dur = None
            for prop in ("duration",):
                try:
                    dur = float(sw.get_editor_property(prop))
                except Exception:
                    pass
            out.append({"name": name, "path": f"{AUDIO_DIR}/{name}.{name}", "wav": str(wav.name), "duration_s": dur})
            log(f"sound {name:<18} duration={dur if dur is None else round(dur, 3)}s")
        except Exception as exc:  # noqa: BLE001
            error(f"sound {name} import failed: {exc}")
    log(f"Imported {len(out)} SoundWave assets")
    return out


# ===========================================================================
# 8. Main
# ===========================================================================

def run() -> None:
    t0 = time.time()
    log("=== ExoWorld Stage 2 vegetation asset pipeline: START ===")
    project_dir = Path(unreal.Paths.project_dir()).resolve()
    src_root = project_dir / "SourceArt" / "Vegetation"
    log(f"Project   : {project_dir}")
    log(f"SourceArt : {src_root}")
    log(f"Engine    : {unreal.SystemLibrary.get_engine_version()}")
    log(f"Renderer  : {renderer_available()}")
    if not src_root.is_dir():
        raise RuntimeError(f"Missing vegetation source art directory: {src_root}")
    REPORT["renderer"] = renderer_available()

    # Previous build report (used to skip unchanged mesh imports).
    prev_report = None
    report_path = src_root / "import_report.json"
    if report_path.is_file():
        try:
            prev_report = json.loads(report_path.read_text(encoding="utf-8"))
        except Exception:
            prev_report = None
    try:
        import os
        reimport = os.environ.get("EXOWORLD_VEG_REIMPORT", "0") == "1" or "-ExoVegReimport" in unreal.SystemLibrary.get_command_line()
    except Exception:
        reimport = False

    do_compile = renderer_available()

    # Manifest-only mode (EXOWORLD_VEG_MANIFEST_ONLY=1 / -ExoVegManifestOnly): rebuild render_manifest.json from
    # the mesh measurements of the previous import report (no .uasset writes -> safe while a game/editor holds the
    # project open). Used to switch the manifest grass to the procedural clumps without touching materials.
    try:
        import os
        manifest_only = os.environ.get("EXOWORLD_VEG_MANIFEST_ONLY", "0") == "1" or "-ExoVegManifestOnly" in unreal.SystemLibrary.get_command_line()
    except Exception:
        manifest_only = False
    if manifest_only:
        if not isinstance(prev_report, dict) or not prev_report.get("meshes"):
            raise RuntimeError("manifest-only mode needs an existing import_report.json with mesh entries")
        meshes = prev_report["meshes"]
        missing_mesh = [n for n in meshes if not asset_exists(mesh_asset_path(n))]
        if missing_mesh:
            raise RuntimeError(f"manifest-only mode: imported meshes missing from content: {missing_mesh}")
        gen_manifest = load_generated_manifest(src_root)
        manifest = build_manifest(meshes, gen_manifest)
        mpath = write_manifest(manifest)
        for kind in ("trees", "shrubs", "grass"):
            for key, blk in manifest[kind].items():
                srcs = []
                for e in blk["detailed"]:
                    srcs.append(("frost:" if e["mesh"].startswith(FROST_MESH_DIR) else "proc:") + e["mesh"].rsplit("/", 1)[-1].split(".")[0]
                                + (f" x{e['scale']}" if "scale" in e else ""))
                log(f"manifest {kind}.{key}: detailed={len(blk['detailed'])} low={len(blk['low'])} -> {srcs}")
        log(f"=== ExoWorld vegetation manifest-only rebuild: DONE in {time.time() - t0:.1f}s (manifest={mpath}; no .uasset written) ===")
        return

    # 1) MPC
    mpc = ensure_mpc()
    if mpc is None:
        raise RuntimeError("MPC_ExoWind could not be created")

    # 2) Textures
    t1 = time.time()
    import_all_textures(src_root)
    log(f"Textures done in {time.time() - t1:.1f}s")

    # 3) Master materials
    t1 = time.time()
    build_bark_master(mpc, do_compile)
    build_foliage_master(mpc, do_compile)
    build_grass_master(mpc, do_compile)
    build_grass_far_master(mpc, do_compile)
    log(f"Masters done in {time.time() - t1:.1f}s")

    # 4) Material instances
    build_all_mis(mpc)

    # 5) Meshes
    meshes = import_all_meshes(src_root, prev_report, force=reimport)
    REPORT["meshes"] = meshes
    gen_manifest = load_generated_manifest(src_root)
    if gen_manifest:
        REPORT["generated_manifest"] = {
            "generator": gen_manifest.get("generator"),
            "revision": gen_manifest.get("revision"),
            "vertex_color_contract": gen_manifest.get("vertex_color_contract"),
            "grass_uv_regions": gen_manifest.get("grass_uv_regions"),
            "species": gen_manifest.get("species"),
            "notes": gen_manifest.get("notes"),
        }

    # 6) Manifest (hybrid: Frostscape native meshes + Agent I procedural broadleaf trees; procedural fallbacks)
    manifest = build_manifest(meshes, gen_manifest)
    mpath = write_manifest(manifest)
    REPORT["manifest"] = {"path": str(mpath), "content": manifest}
    for kind in ("trees", "shrubs", "grass"):
        for key, blk in manifest[kind].items():
            srcs = []
            for e in blk["detailed"]:
                srcs.append(("frost:" if e["mesh"].startswith(FROST_MESH_DIR) else "proc:") + e["mesh"].rsplit("/", 1)[-1].split(".")[0]
                            + (f" x{e['scale']}" if "scale" in e else ""))
            log(f"manifest {kind}.{key}: detailed={len(blk['detailed'])} low={len(blk['low'])} -> {srcs}")
    if "SM_Axe" not in meshes:
        error("SM_Axe was not imported (required for the axe tool)")

    # Frostscape prerequisites (read-only check: native materials read these MPCs at runtime)
    for mpc_path in ("/Game/Frostscape/WorldSettings/MPC_GlobalWind", "/Game/Frostscape/WorldSettings/MPC_Season"):
        if asset_exists(mpc_path):
            log(f"Frostscape dependency present: {mpc_path}")
        else:
            warn(f"Frostscape dependency missing: {mpc_path} (Frostscape materials need it at runtime)")

    # 7) Audio
    sounds = import_all_sounds(src_root)
    REPORT["sounds"] = sounds
    if len(sounds) < 15:
        error(f"Expected 15 sound waves, imported {len(sounds)}")

    # 8) Verify required assets
    required = [MPC_PATH, f"{MAT_DIR}/M_ExoTreeBark", f"{MAT_DIR}/M_ExoTreeFoliage", f"{MAT_DIR}/M_ExoGrass",
                f"{MAT_DIR}/M_ExoGrassFar",
                f"{MAT_DIR}/MI_CutWood", f"{MAT_DIR}/MI_VegetationDebris", f"{MESH_DIR}/SM_Axe"]
    for key in TREE_KEYS:
        required += [f"{MAT_DIR}/MI_Bark_{key}", f"{MAT_DIR}/MI_Foliage_{key}", mesh_asset_path(f"SM_Tree_{key}_lod")]
    for key in SHRUB_KEYS:
        required += [mesh_asset_path(f"SM_Shrub_{key}_lod")]
    for key in GRASS_KEYS:
        required += [mesh_asset_path(f"SM_Grass_{key}_lod"), f"{MAT_DIR}/MI_Grass_{key}", f"{MAT_DIR}/MI_Grass_{key.replace('grass_', '')}_far"]
    missing = [p for p in required if not asset_exists(p)]
    if missing:
        error(f"Missing required assets after pipeline run: {missing}")

    REPORT["errors"] = list(ERRORS)
    REPORT["elapsed_s"] = round(time.time() - t0, 1)
    report_path = src_root / "import_report.json"
    try:
        report_path.write_text(json.dumps(REPORT, indent=2), encoding="utf-8")
    except Exception as exc:
        warn(f"could not write import report: {exc}")

    log("---------- ExoWorld vegetation asset summary ----------")
    log(f"Textures imported : {len(REPORT['textures'])}")
    log(f"Masters           : {[p for p, v in REPORT['materials'].items() if v.get('kind') == 'master']}")
    log(f"Instances         : {len(REPORT['instances'])}")
    log(f"Meshes            : {len(meshes)}")
    log(f"SoundWaves        : {len(sounds)}")
    log(f"Manifest          : {mpath}")
    log(f"=== ExoWorld Stage 2 vegetation asset pipeline: DONE in {time.time() - t0:.1f}s (errors={len(ERRORS)}) ===")
    if ERRORS:
        raise RuntimeError("Vegetation asset pipeline finished with errors:\n" + "\n".join(ERRORS))


if __name__ == "__main__":
    try:
        run()
    except Exception:
        tb = traceback.format_exc()
        unreal.log_error(f"[ExoVeg] Pipeline failed:\n{tb}")
        raise
