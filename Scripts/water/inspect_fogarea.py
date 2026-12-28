# -*- coding: utf-8 -*-
"""Read-only inspection of the user-supplied /Game/FogArea pack (BP class, props, materials, data)."""
import traceback
from pathlib import Path
import unreal

EAL = unreal.EditorAssetLibrary
OUT = Path(__file__).resolve().parents[2] / "Saved" / "water_tools" / "fogarea_inspect.txt"
OUT.parent.mkdir(parents=True, exist_ok=True)
LINES = []


def w(msg):
    LINES.append(str(msg))
    unreal.log(f"[FogInspect] {msg}")


def describe(obj, label, max_props=250):
    w(f"==== {label}: {type(obj).__name__}")
    names = []
    for n in dir(obj):
        if n.startswith("_"):
            continue
        low = n.lower()
        if any(k in low for k in ("fog", "shape", "shaft", "shadow", "noise", "field", "general", "color", "opacity", "density", "scale", "intensity", "mode", "material", "falloff", "speed", "wind", "height", "layer", "bright", "flow", "curl", "volume", "depth", "soft", "blend", "clamp", "distance", "size")):
            names.append(n)
    w("  interesting dir(): " + ", ".join(names[:max_props]))
    # try serializing editor properties
    try:
        txt = obj.get_editor_property("__dict__")
        w(f"  __dict__: {str(txt)[:2000]}")
    except Exception:
        pass


def load(path):
    try:
        return EAL.load_asset(path)
    except Exception as exc:
        w(f"load {path} failed: {exc}")
        return None


def main():
    bp_path = "/Game/FogArea/Blueprints/BP_FogArea"
    w(f"exists {bp_path}: {EAL.does_asset_exist(bp_path)}")
    bp = load(bp_path)
    w(f"bp asset: {bp} type={type(bp).__name__}")
    if bp is not None:
        for meth in ("generated_class", "generated_classes", "simple_construction_script", "parent_class", "blueprint_description"):
            try:
                if callable(getattr(bp, meth, None)):
                    v = getattr(bp, meth)()
                else:
                    v = bp.get_editor_property(meth)
                w(f"  bp.{meth} = {v}")
            except Exception as exc:
                w(f"  bp.{meth} ERR {exc}")
        gen = None
        try:
            gen = bp.generated_class()
            w(f"  generated_class = {gen} path={gen.get_path_name() if gen else None}")
        except Exception as exc:
            w(f"  generated_class ERR {exc}")
        if gen:
            w(f"  class name={gen.get_name()} path={gen.get_path_name()}")
            try:
                cdo = unreal.get_default_object(gen)
                w(f"  CDO = {cdo}")
                describe(cdo, "BP CDO")
                for comp in ("get_editor_property('root_component')",):
                    try:
                        rc = eval(f"cdo.{comp}")
                        w(f"  root={rc}")
                    except Exception as exc:
                        w(f"  root ERR {exc}")
                try:
                    scs = bp.get_editor_property("simple_construction_script")
                    w(f"  SCS = {scs}")
                except Exception as exc:
                    w(f"  SCS ERR {exc}")
            except Exception as exc:
                w(f"  cdo ERR {exc} {traceback.format_exc()}")

    # Materials
    for mp in ("/Game/FogArea/Materials/M_FogArea",
               "/Game/FogArea/Materials/Base/MI_FogArea_Box",
               "/Game/FogArea/Materials/Base/MI_FogArea_Box_DF",
               "/Game/FogArea/Materials/Base/MI_FogArea_Box_Shadows",
               "/Game/FogArea/Materials/Base/MI_FogArea_Box_Shafts",
               "/Game/FogArea/Materials/Base/MI_FogArea_DF",
               "/Game/FogArea/Materials/Base/MI_FogArea_Shadows",
               "/Game/FogArea/Materials/Base/MI_FogArea_Shafts"):
        m = load(mp)
        w(f"==== {mp}: {m} type={type(m).__name__}")
        if m is None:
            continue
        if isinstance(m, unreal.MaterialInterface):
            try:
                w(f"  blend={m.get_blend_mode()} shading={m.get_shading_model()} two_sided={m.get_editor_property('two_sided')} "
                  f"translucency_lighting={m.get_editor_property('translucency_lighting_mode')} "
                  f"ds={m.get_editor_property('dithered_lod_transition') if hasattr(m, 'dithered_lod_transition') else '?'}")
            except Exception as exc:
                w(f"  mat props ERR {exc}")
        if isinstance(m, unreal.MaterialInstance):
            try:
                w(f"  parent={m.get_editor_property('parent')}")
            except Exception as exc:
                w(f"  parent ERR {exc}")
            for getter in ("get_scalar_parameter_value", "get_vector_parameter_value", "get_texture_parameter_value"):
                names = []
                try:
                    if "scalar" in getter:
                        names = [str(n) for n in m.get_editor_property("scalar_parameter_values")]
                        for n in m.get_editor_property("scalar_parameter_values"):
                            w(f"    scalar {n.get_editor_property('parameter_info').get_editor_property('name')} = {n.get_editor_property('parameter_value')}")
                    elif "vector" in getter:
                        for n in m.get_editor_property("vector_parameter_values"):
                            v = n.get_editor_property("parameter_value")
                            w(f"    vector {n.get_editor_property('parameter_info').get_editor_property('name')} = ({v.r},{v.g},{v.b},{v.a})")
                    else:
                        for n in m.get_editor_property("texture_parameter_values"):
                            w(f"    texture {n.get_editor_property('parameter_info').get_editor_property('name')} = {n.get_editor_property('parameter_value')}")
                except Exception as exc:
                    w(f"    {getter} ERR {exc}")

    # Data assets
    for dp in ("/Game/FogArea/Data/S_FogAreaField", "/Game/FogArea/Data/S_FogAreaGeneral", "/Game/FogArea/Data/S_FogAreaNoise",
               "/Game/FogArea/Data/S_FogAreaShadows", "/Game/FogArea/Data/S_FogAreaShafts", "/Game/FogArea/Data/S_FogAreaShape"):
        d = load(dp)
        w(f"==== data {dp}: {d} type={type(d).__name__}")
        if d is None:
            continue
        try:
            for prop in dir(d):
                if prop.startswith("_"):
                    continue
                if prop in ("cast", "get_class", "get_default_object", "get_full_name", "get_name", "get_outer", "get_outermost", "get_path_name", "get_typed_outer", "get_world", "is_package_external", "modify", "rename", "static_class", "get_editor_property", "set_editor_property", "set_editor_properties", "reset_editor_property", "get_class", "get_default_object", "get_fname", "get_outer", "get_package", "get_typed_outer", "is_rooted", "is_template", "is_editor_property_overridden"):
                    continue
                try:
                    v = d.get_editor_property(prop)
                    if not callable(v):
                        w(f"    {prop} = {v}")
                except Exception:
                    pass
        except Exception as exc:
            w(f"  data ERR {exc}")

    # list FogArea assets
    try:
        for a in EAL.list_assets("/Game/FogArea", recursive=True):
            w(f"asset: {a}")
    except Exception as exc:
        w(f"list_assets ERR {exc}")

    OUT.write_text("\n".join(LINES), encoding="utf-8")
    unreal.log(f"[FogInspect] wrote {OUT} ({len(LINES)} lines)")


try:
    main()
except Exception:
    w(traceback.format_exc())
    OUT.write_text("\n".join(LINES), encoding="utf-8")
