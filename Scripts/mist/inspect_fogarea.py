# -*- coding: utf-8 -*-
"""Stage 5.2 FOG - read-only deep inspection of the user /Game/FogArea pack.

Dumps the M_FogArea material graph (domain / blend / two-sided / all expressions + pins),
the material functions it calls, and the BP class / assets, to Saved/mist_tools/fogarea_deep.txt.
Nothing is modified.
"""
import traceback
from pathlib import Path
import unreal

EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary
ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "Saved" / "mist_tools" / "fogarea_deep.txt"
OUT.parent.mkdir(parents=True, exist_ok=True)
LINES = []


def w(msg=""):
    LINES.append(str(msg))


def prop(obj, name, default=None):
    try:
        return obj.get_editor_property(name)
    except Exception:
        return default


def dump_expr(i, e, indent):
    cls = e.get_class().get_name() if e else "?"
    extra = ""
    for p in ("parameter_name", "texture", "default_value", "code", "desc", "function", "r", "g", "b", "a",
              "const_a", "const_b", "input_name", "const_r", "const_g", "const_b", "const_a"):
        v = prop(e, p, None)
        if v is not None:
            sv = str(v).replace("\n", " | ")
            if len(sv) > 400:
                sv = sv[:400] + "..."
            extra += f" {p}={sv}"
    ins = []
    try:
        names = MEL.get_material_expression_input_names(e) or []
        ins = list(names)
    except Exception as exc:
        ins = [f"<ERR {exc}>"]
    outs = []
    try:
        outs = list(MEL.get_material_expression_output_names(e) or [])
    except Exception:
        pass
    w(f"{indent}#{i:02d} {cls} '{e.get_name() if e else '?'}' inputs={ins} outputs={outs}{extra}")


def dump_material(path):
    w(f"==================== {path}")
    m = EAL.load_asset(path)
    if m is None:
        w("  <missing>")
        return
    w(f"  class={type(m).__name__} path={m.get_path_name()}")
    for p in ("material_domain", "blend_mode", "shading_model", "two_sided", "translucency_lighting_mode",
              "blendable_location", "blendable_priority", "is_thin_surface", "refraction_method",
              "used_with_static_mesh", "used_with_static_lighting", "used_with_particle_sprites",
              "used_with_instanced_static_meshes", "used_with_skeletal_mesh", "is_sky", "apply_fogging",
              "enable_separate_translucency", "cast_dynamic_shadow_as_masked", "num_custom_outputs",
              "opacity_mask_clip_value", "dithered_lod_transition", "translucency_pass", "allow_front_layer_translucency"):
        w(f"  {p} = {prop(m, p, '<n/a>')}")
    if isinstance(m, unreal.MaterialInstance):
        w(f"  parent = {prop(m, 'parent')}")
        for lst in ("scalar_parameter_values", "vector_parameter_values", "texture_parameter_values"):
            try:
                for n in prop(m, lst, []) or []:
                    pi = n.get_editor_property("parameter_info")
                    pv = n.get_editor_property("parameter_value")
                    w(f"    {lst} {pi.get_editor_property('name')} = {pv}")
            except Exception as exc:
                w(f"    {lst} ERR {exc}")
        return
    try:
        exprs = MEL.get_material_expressions(m) or []
    except Exception as exc:
        w(f"  get_material_expressions ERR {exc}")
        exprs = []
    w(f"  expressions = {len(exprs)}")
    for i, e in enumerate(exprs):
        dump_expr(i, e, "    ")
    w("  --- material outputs ---")
    try:
        w("  outputs: " + ", ".join([x for x in dir(MEL) if x.startswith("get_material_") or x.startswith("connect_material_property")]))
    except Exception:
        pass
    for mp_name in ("MP_BASE_COLOR", "MP_EMISSIVE_COLOR", "MP_OPACITY", "MP_OPACITY_MASK", "MP_ROUGHNESS", "MP_METALLIC",
                    "MP_SPECULAR", "MP_NORMAL", "MP_WORLD_POSITION_OFFSET", "MP_REFRACTION", "MP_AMBIENT_OCCLUSION",
                    "MP_PIXEL_DEPTH_OFFSET", "MP_DISPLACEMENT", "MP_SHADING_MODEL", "MP_SURFACE_THICKNESS",
                    "MP_SUBSURFACE_COLOR", "MP_CUSTOM_DATA_0", "MP_CUSTOM_DATA_1"):
        mp = getattr(unreal.MaterialProperty, mp_name, None)
        if mp is None:
            continue
        try:
            node = MEL.get_material_property_input_node(m, mp)
            if node is not None:
                w(f"  output {mp_name} <- {node.get_class().get_name()} '{node.get_name()}'")
        except Exception as exc:
            w(f"  output {mp_name} ERR {exc}")


def dump_material_function(path):
    w(f"==================== FUNCTION {path}")
    fn = EAL.load_asset(path)
    if fn is None:
        w("  <missing>")
        return
    w(f"  class={type(fn).__name__}")
    try:
        exprs = MEL.get_material_function_expressions(fn) or []
        w(f"  expressions = {len(exprs)}")
        for i, e in enumerate(exprs):
            dump_expr(i, e, "    ")
    except Exception as exc:
        w(f"  get_material_function_expressions ERR {exc}")
    try:
        ins = MEL.get_material_function_inputs(fn) or []
        outs = MEL.get_material_function_outputs(fn) or []
        w(f"  function inputs={[str(x) for x in ins]}")
        w(f"  function outputs={[str(x) for x in outs]}")
    except Exception as exc:
        w(f"  fn in/out ERR {exc}")


def main():
    dump_material("/Game/FogArea/Materials/M_FogArea")
    dump_material("/Game/FogArea/Materials/Base/MI_FogArea_Box")
    dump_material("/Game/FogArea/Materials/Base/MI_FogArea_DF")
    dump_material("/Game/FogArea/Materials/Base/MI_FogArea_Shadows")
    dump_material("/Game/FogArea/Materials/Base/MI_FogArea_Shafts")
    dump_material_function("/Game/FogArea/Materials/Functions/MF_Fog")
    dump_material_function("/Game/FogArea/Materials/Functions/MF_Shapes")
    w("==================== /Game/FogArea assets with sizes")
    try:
        for a in EAL.list_assets("/Game/FogArea", recursive=True, include_folder=False):
            d = EAL.find_asset_data(a)
            w(f"  {a}  class={d.asset_class_path.asset_name if hasattr(d, 'asset_class_path') else '?'}")
    except Exception as exc:
        w(f"  list ERR {exc}")
    # BP generated class CDO + subobject info
    try:
        bp = EAL.load_asset("/Game/FogArea/Blueprints/BP_FogArea")
        gen = bp.generated_class() if bp else None
        w(f"==================== BP_FogArea generated={gen}")
        if gen:
            cdo = unreal.get_default_object(gen)
            w("  CDO props:")
            for p in ("general_data", "noise_data", "self_shadows_data", "shafts_data", "distance_field_data",
                      "shape_data", "material", "material_mode", "mode", "box_shape", "sprite_scale",
                      "sphere_materials", "box_materials", "mid", "mesh"):
                w(f"    {p} = {prop(cdo, p, '<n/a>')}")
            try:
                w("    components: " + str(cdo.get_components_by_class(unreal.ActorComponent)))
            except Exception as exc:
                w(f"    components ERR {exc}")
        for sm in ("/Game/FogArea/Meshes/SM_FogSphere", "/Game/FogArea/Meshes/SM_FogArea", "/Game/FogArea/Meshes/SM_FogBox"):
            if EAL.does_asset_exist(sm):
                x = EAL.load_asset(sm)
                w(f"  mesh {sm}: {x}")
        w("  assets containing 'SM' in /Game/FogArea:")
        for a in EAL.list_assets("/Game/FogArea", recursive=True, include_folder=False):
            if "/SM_" in a or "/Mesh" in a:
                w("   " + a)
    except Exception:
        w(traceback.format_exc())


try:
    main()
except Exception:
    w(traceback.format_exc())
OUT.write_text("\n".join(LINES), encoding="utf-8")
unreal.log(f"[FogInspectDeep] wrote {OUT} ({len(LINES)} lines)")
