# -*- coding: utf-8 -*-
"""Read-only inspection of /Game/Water/M_ExoWater + MI_Water_Lake: output wiring, expression defaults, MI params."""
import traceback
from pathlib import Path
import unreal

EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary
OUT = Path(__file__).resolve().parents[2] / "Saved" / "water_tools" / "water_material_inspect.txt"
LINES = []


def w(msg=""):
    LINES.append(str(msg))


def describe(node):
    if node is None:
        return "<none>"
    cls = type(node).__name__
    extra = ""
    for p in ("parameter_name", "desc", "texture", "r", "g", "b", "a"):
        try:
            v = node.get_editor_property(p)
            if v is not None and str(v) != "":
                if p == "texture":
                    v = v.get_path_name()
                extra += f" {p}={v}"
        except Exception:
            pass
    try:
        v = node.get_editor_property("default_value")
        extra += f" default={v}"
    except Exception:
        pass
    try:
        v = node.get_editor_property("code")
        extra += " code=" + str(v).strip().replace("\n", " ")[:90]
    except Exception:
        pass
    return f"{cls}({node.get_name()}){extra}"


def trace(node, depth=2, indent="      "):
    w(indent + "- " + describe(node))
    if depth <= 0 or node is None:
        return
    try:
        n_in = MEL.get_num_material_expression_inputs(node)
        for i in range(n_in):
            inp = MEL.get_material_expression_input_node(node, i)
            name = MEL.get_material_expression_input_name(node, i) if hasattr(MEL, "get_material_expression_input_name") else str(i)
            w(f"{indent}    in[{i}] '{name}':")
            trace(inp, depth - 1, indent + "      ")
    except Exception as exc:
        w(f"{indent}  (trace err {exc})")


def main():
    mat = EAL.load_asset("/Game/Water/M_ExoWater")
    w(f"material: {mat} blend={mat.get_editor_property('blend_mode')} shading={mat.get_editor_property('shading_model')} "
      f"two_sided={mat.get_editor_property('two_sided')} tlm={mat.get_editor_property('translucency_lighting_mode')} "
      f"refraction={mat.get_editor_property('refraction_method')} domain={mat.get_editor_property('material_domain')}")
    for prop_name in ("MP_BASE_COLOR", "MP_EMISSIVE_COLOR", "MP_OPACITY", "MP_OPACITY_MASK", "MP_ROUGHNESS", "MP_SPECULAR",
                      "MP_METALLIC", "MP_NORMAL", "MP_REFRACTION", "MP_WORLD_POSITION_OFFSET", "MP_AMBIENT_OCCLUSION"):
        prop = getattr(unreal.MaterialProperty, prop_name, None)
        if prop is None:
            continue
        try:
            node = MEL.get_material_property_input_node(mat, prop)
        except Exception as exc:
            w(f"== {prop_name}: ERR {exc}")
            continue
        w(f"== {prop_name}: {describe(node)}")
        if node is not None:
            try:
                for i in range(MEL.get_num_material_expression_inputs(node)):
                    inp = MEL.get_material_expression_input_node(node, i)
                    nm = ""
                    try:
                        nm = node.get_editor_property("inputs")[i].get_editor_property("input_name")
                    except Exception:
                        nm = str(i)
                    w(f"    in '{nm}': {describe(inp)}")
            except Exception as exc:
                w(f"    (inputs err {exc})")
    w()
    w("=== MI_Water_Lake params")
    mi = EAL.load_asset("/Game/Water/MI_Water_Lake")
    w(f"parent={mi.get_editor_property('parent')}")
    for n in mi.get_editor_property("scalar_parameter_values"):
        pi = n.get_editor_property("parameter_info")
        w(f"  scalar {pi.get_editor_property('name')} = {n.get_editor_property('parameter_value')}")
    for n in mi.get_editor_property("vector_parameter_values"):
        pi = n.get_editor_property("parameter_info")
        v = n.get_editor_property("parameter_value")
        w(f"  vector {pi.get_editor_property('name')} = ({v.r},{v.g},{v.b},{v.a})")
    for n in mi.get_editor_property("texture_parameter_values"):
        pi = n.get_editor_property("parameter_info")
        w(f"  texture {pi.get_editor_property('name')} = {n.get_editor_property('parameter_value')}")
    w()
    w("=== all expressions in M_ExoWater")
    try:
        for e in mat.get_editor_property("expression_collection").get_editor_property("expressions") if False else []:
            pass
    except Exception:
        pass


try:
    main()
except Exception:
    w(traceback.format_exc())
OUT.write_text("\n".join(LINES), encoding="utf-8")
unreal.log(f"[WaterInspect] wrote {OUT}")
