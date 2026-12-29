import unreal
EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary
MP = unreal.MaterialProperty
p = "/Game/Rocks/Materials/M_RockHighlight"
m = EAL.load_asset(p)
unreal.log("[Probe] loaded=%s class=%s" % (m, type(m).__name__ if m else None))
if m:
    for prop in ("blend_mode", "shading_model", "two_sided", "used_with_static_mesh", "used_with_instanced_static_meshes", "material_domain"):
        try:
            unreal.log("[Probe] %s = %s" % (prop, m.get_editor_property(prop)))
        except Exception as e:
            unreal.log("[Probe] %s ERR %s" % (prop, e))
    for name, mp in (("BASE_COLOR", MP.MP_BASE_COLOR), ("EMISSIVE", MP.MP_EMISSIVE_COLOR), ("OPACITY", MP.MP_OPACITY)):
        try:
            node = MEL.get_material_property_input_node(m, mp)
            if node is None:
                unreal.log("[Probe] %s -> None" % name); continue
            out = {"class": type(node).__name__, "name": node.get_name()}
            for prop in ("r", "g", "b", "a", "constant", "default_value"):
                try:
                    out[prop] = str(node.get_editor_property(prop))
                except Exception:
                    pass
            unreal.log("[Probe] %s -> %s" % (name, out))
        except Exception as e:
            unreal.log("[Probe] %s ERR %s" % (name, e))
    try:
        unreal.log("[Probe] num expressions = %d" % MEL.get_num_material_expressions(m))
    except Exception as e:
        unreal.log("[Probe] num expr ERR %s" % e)
    try:
        unreal.log("[Probe] compile errors = %s" % (MEL.get_material_error_expressions(m),))
    except Exception as e:
        unreal.log("[Probe] errs ERR %s" % e)
