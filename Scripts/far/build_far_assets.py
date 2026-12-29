# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent FARTERRAIN) - far terrain material pipeline (idempotent, UE 5.9 editor Python).

Run:
    powershell -ExecutionPolicy Bypass -File Scripts\far\run_far_assets.ps1

Builds:
  /Game/Far/M_FarTerrain   Opaque Default Lit vertex-colour material for the far terrain layer:
                             - VertexColor.RGB  -> BaseColor (linear albedo written by the far tile baker)
                             - VertexColor.A    -> far-water gloss mask (0 terrain, 1 water surface):
                                                    Roughness = lerp(GroundRoughness, WaterRoughness, A)
                                                    Specular  = lerp(GroundSpecular, WaterSpecular, A)
                             - distance haze: BaseColor = lerp(VC*Brightness, HazeColor, smoothstep(HazeStart, HazeEnd, PixelDepth) * Haze)
                               (scalar parameters Haze / HazeStart / HazeEnd are driven live by C++ cvars
                                Exo.FarTerrain.Haze / HazeStart / HazeEnd through a dynamic material instance)
                             - no textures, no samplers, no normal map (geometry normals), single FLOAT pass.
  SourceArt/Far/build_report.json + Saved/far_tools/build_report.json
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
MP = unreal.MaterialProperty
BM = unreal.BlendMode
SM_TYPE = unreal.MaterialShadingModel

ROOT = Path(__file__).resolve().parents[2]
SRC_DIR = ROOT / "SourceArt" / "Far"
REPORT_MIRROR = ROOT / "Saved" / "far_tools" / "build_report.json"
FAR_DIR = "/Game/Far"
MAT_NAME = "M_FarTerrain"
MAT_PATH = f"{FAR_DIR}/{MAT_NAME}"

ERRORS: list[str] = []
WARNINGS: list[str] = []
REPORT: dict = {"material": {}, "warnings": []}


def log(msg: str) -> None:
    unreal.log(f"[ExoFar] {msg}")


def warn(msg: str) -> None:
    WARNINGS.append(msg)
    REPORT["warnings"].append(msg)
    unreal.log_warning(f"[ExoFar] {msg}")


def error(msg: str) -> None:
    ERRORS.append(msg)
    unreal.log_error(f"[ExoFar] {msg}")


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


def prop_safe(obj, name):
    try:
        return obj.get_editor_property(name)
    except Exception:  # noqa: BLE001
        return None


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


HLSL_BASECOLOR = """// Far terrain albedo: linear vertex colour * Brightness, broken up with cheap world-space sine detail
// (14-17 m patches fading 400 m -> 2.4 km, 3-4 m grain fading 60 m -> 320 m; terrain only, no water),
// then blended toward the horizon haze colour with view distance.
// Haze / HazeStart / HazeEnd are scalar parameters overridden per frame by UExoFarTerrainSubsystem (cvars Exo.FarTerrain.Haze*).
float3 col = VC * Brightness;
if (Gloss < 0.5)
{
    float2 p = WorldPos.xy;
    float n1 = sin(p.x * 0.0043 + 1.9 * sin(p.y * 0.0037 + 0.5)) * sin(p.y * 0.0051 + 1.4 * sin(p.x * 0.0031 + 1.1));
    float n2 = sin(p.x * 0.0155 + 1.2 * sin(p.y * 0.0130 + 2.0)) * sin(p.y * 0.0190 + 0.9 * sin(p.x * 0.0110));
    float fade1 = 1.0 - saturate((PixDepth - DetailMidEnd) / max(DetailFarEnd - DetailMidEnd, 1.0));
    float fade2 = 1.0 - saturate((PixDepth - DetailNearEnd) / max(DetailMidEnd - DetailNearEnd, 1.0));
    col *= 1.0 + (0.13 * n1 * fade1 + 0.065 * n2 * fade2) * DetailStrength;
}
float t = saturate((PixDepth - HazeStart) / max(HazeEnd - HazeStart, 1.0));
t = t * t * (3.0 - 2.0 * t);
return lerp(col, HazeColor, t * saturate(Haze));"""

HLSL_ROUGHNESS = """// Terrain is matte; far water (Gloss = 1) is glossy so lakes pick up the sky / sun reflection at range.
return saturate(lerp(GroundRoughness, WaterRoughness, saturate(Gloss)));"""

HLSL_SPECULAR = """// Water gets a stronger dielectric specular so distant lake surfaces glint under the sun.
return saturate(lerp(GroundSpecular, WaterSpecular, saturate(Gloss)));"""


def build_material(do_compile: bool):
    mat = None
    try:
        if EAL.does_asset_exist(MAT_PATH):
            mat = EAL.load_asset(MAT_PATH)
    except Exception:  # noqa: BLE001
        mat = None
    if mat is not None and not isinstance(mat, unreal.Material):
        raise RuntimeError(f"{MAT_PATH} exists but is not a Material")
    if mat is None:
        EAL.make_directory(FAR_DIR)
        mat = ASSET_TOOLS.create_asset(MAT_NAME, FAR_DIR, unreal.Material, unreal.MaterialFactoryNew())
        if mat is None:
            raise RuntimeError(f"Could not create {MAT_PATH}")
    MEL.delete_all_material_expressions(mat)

    mat.set_editor_property("blend_mode", BM.BLEND_OPAQUE)
    mat.set_editor_property("shading_model", SM_TYPE.MSM_DEFAULT_LIT)
    # Two-sided: the tile border skirts that hide LOD seam cracks are vertical walls seen from both sides.
    mat.set_editor_property("two_sided", True)
    mat.set_editor_property("used_with_static_mesh", True)
    mat.set_editor_property("used_with_instanced_static_meshes", True)
    for prop, val in (("used_with_skeletal_mesh", False), ("dithered_lod_transition", False),
                      ("cast_dynamic_shadow_as_masked", False), ("allow_front_layer_translucency", False)):
        try:
            mat.set_editor_property(prop, val)
        except Exception:  # noqa: BLE001
            pass

    g = Graph(mat)

    # Inputs
    vc = g.expr("VertexColor", -3400, -400)
    pix = g.expr("PixelDepth", -3400, -260)
    wpos = g.expr("WorldPosition", -3400, -540)

    # Parameters
    P_bright = g.scalar("Brightness", 1.0, -3400, -120)
    P_haze = g.scalar("Haze", 0.52, -3400, -50)
    P_hstart = g.scalar("HazeStart", 120000.0, -3400, 20)
    P_hend = g.scalar("HazeEnd", 320000.0, -3400, 90)
    # Cool blue-grey horizon haze: the rim blends toward the sky colour measured at the horizon (~sRGB 134,154,148).
    # Linear (0.07, 0.23, 0.32) at Haze 0.52 turns a sunlit ~0.40/0.31/0.18 rim into ~0.25/0.27/0.25, which the
    # sky-atmosphere aerial perspective then lifts to the horizon sky tone (measured rim ~sRGB 150,158,150 before).
    P_hcolor = g.vector("HazeColor", (0.07, 0.23, 0.32), -3400, 170)
    P_grough = g.scalar("GroundRoughness", 0.92, -3400, 280)
    P_wrough = g.scalar("WaterRoughness", 0.10, -3400, 350)
    P_gspec = g.scalar("GroundSpecular", 0.35, -3400, 420)
    P_wspec = g.scalar("WaterSpecular", 0.60, -3400, 490)
    P_dstr = g.scalar("DetailStrength", 1.15, -3400, 560)
    P_dnear = g.scalar("DetailNearEnd", 6000.0, -3400, 630)
    P_dmid = g.scalar("DetailMidEnd", 40000.0, -3400, 700)
    P_dfar = g.scalar("DetailFarEnd", 240000.0, -3400, 770)

    # BaseColor = VC*Brightness * world-space detail (terrain only) -> haze lerp by PixelDepth
    c_base = g.custom(-2400, -320, HLSL_BASECOLOR,
                      ["VC", "Gloss", "WorldPos", "Brightness", "PixDepth", "HazeStart", "HazeEnd", "Haze", "HazeColor",
                       "DetailStrength", "DetailNearEnd", "DetailMidEnd", "DetailFarEnd"], "FLOAT3", "FarTerrain BaseColor")
    g.link(vc, ["RGB", "RGBA", ""], c_base, "VC")
    g.link(vc, ["A"], c_base, "Gloss")
    g.link(wpos, ["", "XYZ"], c_base, "WorldPos")
    g.link(P_bright, "", c_base, "Brightness")
    g.link(pix, "", c_base, "PixDepth")
    g.link(P_hstart, "", c_base, "HazeStart")
    g.link(P_hend, "", c_base, "HazeEnd")
    g.link(P_haze, "", c_base, "Haze")
    g.link(P_hcolor, ["RGB", "RGBA"], c_base, "HazeColor")
    g.link(P_dstr, "", c_base, "DetailStrength")
    g.link(P_dnear, "", c_base, "DetailNearEnd")
    g.link(P_dmid, "", c_base, "DetailMidEnd")
    g.link(P_dfar, "", c_base, "DetailFarEnd")

    # Roughness
    c_rough = g.custom(-2400, 40, HLSL_ROUGHNESS, ["Gloss", "GroundRoughness", "WaterRoughness"], "FLOAT1", "FarTerrain Roughness")
    g.link(vc, ["A"], c_rough, "Gloss")
    g.link(P_grough, "", c_rough, "GroundRoughness")
    g.link(P_wrough, "", c_rough, "WaterRoughness")

    # Specular
    c_spec = g.custom(-2400, 240, HLSL_SPECULAR, ["Gloss", "GroundSpecular", "WaterSpecular"], "FLOAT1", "FarTerrain Specular")
    g.link(vc, ["A"], c_spec, "Gloss")
    g.link(P_gspec, "", c_spec, "GroundSpecular")
    g.link(P_wspec, "", c_spec, "WaterSpecular")

    g.out(c_base, "", MP.MP_BASE_COLOR)
    g.out(c_rough, "", MP.MP_ROUGHNESS)
    if hasattr(MP, "MP_SPECULAR"):
        g.out(c_spec, "", MP.MP_SPECULAR)
    else:
        warn("MP_SPECULAR not available in this engine build")

    try:
        MEL.layout_material_expressions(mat)
    except Exception as exc:  # noqa: BLE001
        warn(f"layout skipped: {exc}")

    save_asset(mat, MAT_PATH)
    REPORT["material"] = {
        "path": MAT_PATH,
        "shading_model": str(prop_safe(mat, "shading_model")),
        "blend_mode": str(prop_safe(mat, "blend_mode")),
        "two_sided": bool(prop_safe(mat, "two_sided")),
        "used_with_static_mesh": bool(prop_safe(mat, "used_with_static_mesh")),
        "stage": "5.5 far terrain vertex-colour material (haze + far-water gloss)",
    }
    try:
        params = {}
        for n in ("Brightness", "Haze", "HazeStart", "HazeEnd", "GroundRoughness", "WaterRoughness", "GroundSpecular", "WaterSpecular",
                  "DetailStrength", "DetailNearEnd", "DetailMidEnd", "DetailFarEnd"):
            params[n] = float(MEL.get_material_default_scalar_parameter_value(mat, n))
        col = MEL.get_material_default_vector_parameter_value(mat, "HazeColor")
        params["HazeColor"] = [round(float(col.r), 3), round(float(col.g), 3), round(float(col.b), 3)]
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
                }
                REPORT["material"]["compile_stats"] = stats
                log(f"{MAT_PATH} compiled: {stats}")
        except Exception as exc:  # noqa: BLE001
            error(f"recompile failed: {exc}")
    return mat


def main():
    t0 = time.time()
    try:
        build_material(do_compile=True)
    except Exception as exc:  # noqa: BLE001
        error(f"material build failed: {exc}\n{traceback.format_exc()}")
    REPORT["errors"] = ERRORS
    REPORT["seconds"] = round(time.time() - t0, 2)
    REPORT["ok"] = len(ERRORS) == 0
    for d in (SRC_DIR, REPORT_MIRROR.parent):
        try:
            d.mkdir(parents=True, exist_ok=True)
            (d / "build_report.json").write_text(json.dumps(REPORT, indent=2), encoding="utf-8")
        except Exception as exc:  # noqa: BLE001
            unreal.log_warning(f"[ExoFar] report write failed ({d}): {exc}")
    log(f"Done in {REPORT['seconds']} s: ok={REPORT['ok']} errors={len(ERRORS)} warnings={len(WARNINGS)}")
    if ERRORS:
        raise RuntimeError("; ".join(ERRORS[:3]))


if __name__ == "__main__":
    main()
