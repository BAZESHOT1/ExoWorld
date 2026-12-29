# -*- coding: utf-8 -*-
"""Quick inspection of /Game/Sky/M_MoonDisc + T_MoonAlbedo (report to Saved/sky_tools/inspect_moon.txt)."""
from pathlib import Path
import unreal

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "Saved" / "sky_tools" / "inspect_moon.txt"
L = []


def log(m):
    L.append(str(m))
    unreal.log(f"[ExoMoonInspect] {m}")


try:
    MEL = unreal.MaterialEditingLibrary
    mat = unreal.load_asset("/Game/Sky/M_MoonDisc")
    log(f"mat={mat}")
    for prop in ("MP_EMISSIVE_COLOR", "MP_OPACITY", "MP_BASE_COLOR"):
        try:
            node = MEL.get_material_property_input_node(mat, getattr(unreal.MaterialProperty, prop))
            log(f"{prop} input node = {node.get_name() if node else None} ({node.get_class().get_name() if node else None})")
        except Exception as exc:  # noqa: BLE001
            log(f"{prop} query failed: {exc}")
    for n in ("MoonBrightness", "MoonOpacity"):
        log(f"scalar {n} = {MEL.get_material_default_scalar_parameter_value(mat, n)}")
    v = MEL.get_material_default_vector_parameter_value(mat, "MoonTint")
    log(f"vector MoonTint = ({v.r}, {v.g}, {v.b}, {v.a})")
    log(f"two_sided={mat.get_editor_property('two_sided')} blend={mat.get_editor_property('blend_mode')} shading={mat.get_editor_property('shading_model')} fog={mat.get_editor_property('use_translucency_vertex_fog')}")
    log(f"used_with_static_mesh={mat.get_editor_property('used_with_static_mesh')} used_with_static_lighting={mat.get_editor_property('used_with_static_lighting')}")
    tex = unreal.load_asset("/Game/Sky/T_MoonAlbedo")
    log(f"tex={tex} size={tex.blueprint_get_size_x()}x{tex.blueprint_get_size_y()} srgb={tex.get_editor_property('srgb')}")
    try:
        t = unreal.load_asset("/Game/Sky/SM_SkyDome")
        log(f"dome mesh material0 = {t.get_material(0)}")
    except Exception as exc:  # noqa: BLE001
        log(f"mesh query failed: {exc}")
except Exception as exc:  # noqa: BLE001
    log(f"FATAL {exc}")
OUT.parent.mkdir(parents=True, exist_ok=True)
OUT.write_text("\n".join(L), encoding="utf-8")
