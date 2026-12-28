# -*- coding: utf-8 -*-
"""Third pass: FogArea material parameter names + enums."""
import traceback
from pathlib import Path
import unreal

EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary
OUT = Path(__file__).resolve().parents[2] / "Saved" / "water_tools" / "fogarea_inspect3.txt"
LINES = []


def w(msg=""):
    LINES.append(str(msg))


def main():
    for ep, name in (("/Game/FogArea/Data/E_FogAreaMaterialType", "MaterialType"), ("/Game/FogArea/Data/E_FogAreaMode", "Mode"),
                     ("/Game/FogArea/Data/E_FogAreaColorChannel", "ColorChannel")):
        e = EAL.load_asset(ep)
        w(f"enum {name}: {e}")
        try:
            w("   " + ", ".join([f"{k}={v}" for k, v in e.get_editor_property("__dict__").items()]))
        except Exception as exc:
            w(f"   ERR {exc}")

    for mp in ("/Game/FogArea/Materials/M_FogArea",
               "/Game/FogArea/Materials/Base/MI_FogArea_Box",
               "/Game/FogArea/Materials/Base/MI_FogArea_Box_DF"):
        m = EAL.load_asset(mp)
        w(f"=== {mp}")
        for fn in ("get_scalar_parameter_names", "get_vector_parameter_names", "get_texture_parameter_names", "get_static_switch_parameter_names"):
            try:
                names = getattr(MEL, fn)(m)
                w(f"  {fn}: {list(names)}")
            except Exception as exc:
                w(f"  {fn} ERR {exc}")
        if isinstance(m, unreal.MaterialInstance):
            for prop in ("scalar_parameter_values", "vector_parameter_values", "texture_parameter_values"):
                try:
                    for n in m.get_editor_property(prop):
                        pi = n.get_editor_property("parameter_info")
                        pv = n.get_editor_property("parameter_value")
                        w(f"  {prop.split('_')[0]} {pi.get_editor_property('name')} = {pv}")
                except Exception as exc:
                    w(f"  {prop} ERR {exc}")
        # material properties
        for prop in ("blend_mode", "shading_model", "material_domain", "two_sided", "translucency_lighting_mode",
                     "blendable_location", "blendable_priority", "refraction_method", "used_with_instanced_static_meshes",
                     "used_with_static_lighting", "used_with_particle_sprites", "is_thin_surface"):
            try:
                w(f"  {prop} = {m.get_editor_property(prop)}")
            except Exception:
                pass
        try:
            layers = m.get_editor_property("expression_collection")
            w(f"  expression_collection = {layers}")
        except Exception:
            pass
    w("")
    w("### BP generated class parent + interfaces")
    bp = EAL.load_asset("/Game/FogArea/Blueprints/BP_FogArea")
    gen = bp.generated_class()
    for a in ("get_super_class", "get_interfaces"):
        try:
            getattr(gen, a)()
            w(f"  {a}: {getattr(gen, a)()}")
        except Exception as exc:
            w(f"  {a} ERR {exc}")
    try:
        w("  CDO flags: hidden=" + str(unreal.get_default_object(gen).get_editor_property("hidden")))
    except Exception as exc:
        w(f"  flags ERR {exc}")
    # Try to inspect the BP's new variables / component templates via CDO class default subobjects
    try:
        subobjs = unreal.GameplayStatics.get_all_actors_of_class  # noqa
    except Exception:
        pass
    try:
        w("  class default subobjects: " + str(unreal.get_default_object(gen).get_components_by_class(unreal.ActorComponent)))
    except Exception as exc:
        w(f"  components ERR {exc}")


try:
    main()
except Exception:
    w(traceback.format_exc())
OUT.write_text("\n".join(LINES), encoding="utf-8")
unreal.log(f"[FogInspect3] wrote {OUT}")
