# -*- coding: utf-8 -*-
"""Stage 5.3 FOG - read-only inspection of /Game/Water/Mist assets (material graph defaults + mesh materials).

Writes Saved/mist_tools/mist_assets.txt. Nothing is modified.
"""
import traceback
from pathlib import Path
import unreal

EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary
ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "Saved" / "mist_tools" / "mist_assets.txt"
OUT.parent.mkdir(parents=True, exist_ok=True)
LINES = []


def w(msg=""):
    LINES.append(str(msg))


def prop(obj, name, default="<n/a>"):
    try:
        return obj.get_editor_property(name)
    except Exception:
        return default


def main():
    mat_path = "/Game/Water/Mist/M_MistSoft"
    mat = EAL.load_asset(mat_path)
    w(f"=== {mat_path}: {mat}")
    if mat:
        for p in ("material_domain", "blend_mode", "shading_model", "two_sided", "translucency_lighting_mode",
                  "translucency_pass", "allow_front_layer_translucency", "used_with_static_mesh",
                  "used_with_instanced_static_meshes", "used_with_nanite", "opacity_mask_clip_value"):
            w(f"  {p} = {prop(mat, p)}")
        for n in sorted(MEL.get_scalar_parameter_names(mat) or []):
            w(f"  scalar {n} = {MEL.get_material_default_scalar_parameter_value(mat, n)}")
        for n in sorted(MEL.get_vector_parameter_names(mat) or []):
            w(f"  vector {n} = {MEL.get_material_default_vector_parameter_value(mat, n)}")
        for n in sorted(MEL.get_static_switch_parameter_names(mat) or []):
            w(f"  switch {n} = {MEL.get_material_default_static_switch_parameter_value(mat, n)}")
        try:
            exprs = MEL.get_material_expressions(mat) or []
            w(f"  expressions ({len(exprs)}):")
            for i, e in enumerate(exprs):
                cls = e.get_class().get_name()
                if cls in ("MaterialExpressionCustom", "MaterialExpressionScalarParameter", "MaterialExpressionVectorParameter",
                           "MaterialExpressionDepthFade"):
                    extra = ""
                    for p in ("parameter_name", "default_value", "code", "fade_distance_default", "opacity_default",
                              "description"):
                        v = prop(e, p, None)
                        if v is not None:
                            sv = str(v).replace("\n", " | ")
                            if len(sv) > 220:
                                sv = sv[:220] + "..."
                            extra += f" {p}={sv}"
                    w(f"    #{i:02d} {cls}{extra}")
            w("  outputs:")
            for mpn in ("MP_BASE_COLOR", "MP_EMISSIVE_COLOR", "MP_OPACITY", "MP_OPACITY_MASK", "MP_ROUGHNESS", "MP_METALLIC", "MP_SPECULAR"):
                mp = getattr(unreal.MaterialProperty, mpn, None)
                if mp is None:
                    continue
                node = MEL.get_material_property_input_node(mat, mp)
                if node is not None:
                    w(f"    {mpn} <- {node.get_class().get_name()} '{node.get_name()}'")
            errs = MEL.get_material_error_expressions(mat) or []
            w(f"  compile error expressions: {[str(x) for x in errs]}")
        except Exception as exc:
            w(f"  graph dump ERR {exc}")
    mesh = EAL.load_asset("/Game/Water/Mist/SM_MistPuff")
    w(f"=== /Game/Water/Mist/SM_MistPuff: {mesh}")
    if mesh:
        try:
            ns = prop(mesh, "nanite_settings", None)
            w(f"  nanite enabled = {prop(ns, 'enabled') if ns else '?'}")
            m0 = mesh.get_material(0)
            w(f"  material[0] = {m0.get_path_name() if m0 else None}")
            if m0:
                w(f"    blend={prop(m0, 'blend_mode')} shading={prop(m0, 'shading_model')} two_sided={prop(m0, 'two_sided')}")
        except Exception as exc:
            w(f"  mesh info ERR {exc}")
    tex = EAL.load_asset("/Game/Water/Mist/T_MistNoise")
    w(f"=== T_MistNoise: {tex} srgb={prop(tex, 'srgb')} comp={prop(tex, 'compression_settings')}")
    OUT.write_text("\n".join(LINES), encoding="utf-8")
    unreal.log(f"[ExoMistInspect] wrote {OUT} ({len(LINES)} lines)")


try:
    main()
except Exception:
    w(traceback.format_exc())
    OUT.write_text("\n".join(LINES), encoding="utf-8")
