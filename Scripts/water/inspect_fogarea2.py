# -*- coding: utf-8 -*-
"""Second pass inspection of /Game/FogArea: BP struct defaults, functions, material params."""
import traceback
from pathlib import Path
import unreal

EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary
OUT = Path(__file__).resolve().parents[2] / "Saved" / "water_tools" / "fogarea_inspect2.txt"
OUT.parent.mkdir(parents=True, exist_ok=True)
LINES = []


def w(msg=""):
    LINES.append(str(msg))


def dump_struct(v, indent="    "):
    if v is None:
        w(f"{indent}<None>")
        return
    t = type(v)
    w(f"{indent}<{t.__name__}> {v}")
    try:
        for prop in v.keys() if hasattr(v, "keys") else []:
            try:
                w(f"{indent}  {prop} = {v.get_editor_property(prop)}")
            except Exception as exc:
                w(f"{indent}  {prop} ERR {exc}")
        return
    except Exception:
        pass
    if hasattr(t, "__members__"):
        for k in t.__members__:
            try:
                if k.startswith("_"):
                    continue
                val = v.get_editor_property(k)
                w(f"{indent}  {k} = {val}")
            except Exception:
                pass


def main():
    w("### dir(unreal) fog-related:")
    w(", ".join([n for n in dir(unreal) if "fog" in n.lower()]))
    w()
    w("### dir(unreal) FogArea-ish struct types:")
    for n in dir(unreal):
        if "fogarea" in n.lower():
            t = getattr(unreal, n)
            w(f"  {n}: {t}")
            try:
                for k in dir(t):
                    if k.startswith("_") or k in ("cast", "get_class", "get_default_object", "static_class"):
                        continue
                    w(f"      .{k}")
            except Exception as exc:
                w(f"      ERR {exc}")
    w()

    bp = EAL.load_asset("/Game/FogArea/Blueprints/BP_FogArea")
    gen = bp.generated_class()
    cdo = unreal.get_default_object(gen)
    w("### CDO props")
    for prop in ("box_materials", "sphere_materials", "material", "material_mode", "mode", "box_shape", "shape_data",
                 "general_data", "noise_data", "shadows_data", "self_shadows_data", "shafts_data", "distance_field_data",
                 "sprite_scale", "data_layers", "tags", "initial_life_span", "root_component", "static_mesh_component",
                 "box_component", "sphere_component"):
        try:
            v = cdo.get_editor_property(prop)
            if isinstance(v, unreal.StructBase):
                w(f"  {prop}:")
                dump_struct(v, "      ")
            else:
                w(f"  {prop} = {v} ({type(v).__name__})")
        except Exception as exc:
            w(f"  {prop} ERR {exc}")
    w()
    w("### CDO all editor-readable props (scan)")
    w("  dir: " + ", ".join([n for n in dir(cdo) if not n.startswith("_")]))
    w()
    w("### BP functions/events")
    try:
        w("  " + ", ".join([str(x) for x in gen.get_editor_property("func_map").keys()]) if hasattr(gen, "func_map") else "no func_map")
    except Exception as exc:
        w(f"  func_map ERR {exc}")
    try:
        fns = unreal.EditorAssetLibrary.get_metadata_tag_values(bp)
    except Exception:
        pass
    try:
        for name in ("set_general_data", "set_noise_data", "set_shafts_data", "set_shadows_data", "set_shape_data", "set_distance_field_data", "get_channel_color", "make_noise"):
            fn = getattr(cdo, name, None)
            w(f"  fn {name}: {fn} doc={getattr(fn, '__doc__', '')!r}"[:1500])
    except Exception as exc:
        w(f"  fn ERR {exc}")
    w()

    w("### M_FogArea material info")
    m = EAL.load_asset("/Game/FogArea/Materials/M_FogArea")
    for prop in ("blend_mode", "shading_model", "material_domain", "two_sided", "translucency_lighting_mode",
                 "cast_dynamic_shadow_as_masked", "dithered_lod_transition", "opacity_mask_clip_value",
                 "refraction_method", "is_thin_surface", "blendable_location", "blendable_priority", "used_with_static_lighting"):
        try:
            w(f"  {prop} = {m.get_editor_property(prop)}")
        except Exception as exc:
            w(f"  {prop} ERR {exc}")
    for fn in ("get_scalar_parameter_names", "get_vector_parameter_names", "get_texture_parameter_names", "get_static_switch_parameter_names"):
        try:
            names = getattr(MEL, fn)(m, False)
            w(f"  {fn}: {list(names)}")
        except Exception as exc:
            w(f"  {fn} ERR {exc}")
    try:
        names = MEL.get_scalar_parameter_names(m, True)
        w(f"  all scalar params (incl. layers): {list(names)}")
        names = MEL.get_vector_parameter_names(m, True)
        w(f"  all vector params: {list(names)}")
        names = MEL.get_texture_parameter_names(m, True)
        w(f"  all texture params: {list(names)}")
    except Exception as exc:
        w(f"  all params ERR {exc}")
    w()

    w("### MI_FogArea_Box full params")
    mi = EAL.load_asset("/Game/FogArea/Materials/Base/MI_FogArea_Box")
    for prop in ("parent", "scalar_parameter_values", "vector_parameter_values", "texture_parameter_values"):
        try:
            v = mi.get_editor_property(prop)
            if prop == "parent":
                w(f"  parent = {v}")
            else:
                for n in v:
                    pi = n.get_editor_property("parameter_info")
                    pv = n.get_editor_property("parameter_value")
                    w(f"  {prop.split('_')[0]} {pi.get_editor_property('name')} = {pv} (override={n.get_editor_property('association')})")
        except Exception as exc:
            w(f"  {prop} ERR {exc}")
    w()

    w("### MF_Fog / MF_Shapes info (functions)")
    for fp in ("/Game/FogArea/Materials/Functions/MF_Fog", "/Game/FogArea/Materials/Functions/MF_Shapes"):
        f = EAL.load_asset(fp)
        w(f"  {fp}: {f} type={type(f).__name__}")
        if f is not None:
            for prop in ("material_expression_list",):
                try:
                    lst = f.get_editor_property(prop)
                    w(f"    {prop}: {len(lst)} expressions")
                    for e in lst:
                        desc = None
                        txt = ""
                        try:
                            desc = e.get_editor_property("desc")
                        except Exception:
                            pass
                        try:
                            cp = e.get_editor_property("code")
                            txt = " code=" + str(cp)[:160].replace("\n", " ")
                        except Exception:
                            pass
                        try:
                            pn = e.get_editor_property("parameter_name")
                            txt += f" param={pn}"
                        except Exception:
                            pass
                        w(f"      - {e.get_name()} ({type(e).__name__}) desc={desc!r}{txt}")
                except Exception as exc:
                    w(f"    {prop} ERR {exc}")


try:
    main()
except Exception:
    w(traceback.format_exc())
OUT.write_text("\n".join(LINES), encoding="utf-8")
unreal.log(f"[FogInspect2] wrote {OUT}")
