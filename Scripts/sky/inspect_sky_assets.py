# -*- coding: utf-8 -*-
"""Inspect engine volumetric cloud + sky assets (report to Saved/sky_tools/inspect_assets.txt)."""
from __future__ import annotations

import traceback
from pathlib import Path

import unreal

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "Saved" / "sky_tools" / "inspect_assets.txt"
OUT.parent.mkdir(parents=True, exist_ok=True)
LINES: list[str] = []


def log(msg: str) -> None:
    LINES.append(str(msg))
    unreal.log(f"[ExoSkyInspect] {msg}")


def dump_props(obj, label: str, skip=()):
    log(f"--- {label}: {obj.get_class().get_name() if obj else None} path={obj.get_path_name() if obj else None}")
    if obj is None:
        return
    for name in dir(obj):
        if name.startswith("_"):
            continue
        low = name.lower()
        if any(k in low for k in skip):
            continue
        if any(k in low for k in ("scalar_parameter", "vector_parameter", "texture_parameter", "switch", "static_switch", "parent", "base_property",
                                  "blend_mode", "shading_model", "material_domain", "two_sided", "layer_", "tracing", "altitude", "view_sample",
                                  "shadow_", "sky_light", "reflection_", "planet_radius", "ground_albedo", "aerial", "stop_tracing", "sample_count",
                                  "material", "is_sky", "use_translucency", "blendable", "translucency")):
            if name.startswith("set_") or name.startswith("get_"):
                continue
            try:
                val = obj.get_editor_property(name)
                s = str(val)
                if len(s) > 220:
                    s = s[:220] + "..."
                log(f"   {name} = {s}")
            except Exception as exc:  # noqa: BLE001
                log(f"   {name} = <error {exc}>")


def main():
    EAL = unreal.EditorAssetLibrary
    MEL = unreal.MaterialEditingLibrary
    paths = [
        "/Engine/EngineSky/VolumetricClouds/m_SimpleVolumetricCloud",
        "/Engine/EngineSky/VolumetricClouds/m_SimpleVolumetricCloud_Inst",
        "/Engine/EngineSky/M_AdvancedSkyDome",
        "/Engine/EngineSky/SM_SkySphere",
    ]
    for p in paths:
        try:
            a = None
            try:
                a = unreal.load_asset(p)
            except Exception as exc:  # noqa: BLE001
                log(f"load_asset({p}) raised: {exc}")
            log(f"load_asset({p}) -> {a.get_class().get_name() if a else None}")
            if a is None:
                continue
            log(f"loaded {p}: {a.get_class().get_name() if a else None}")
            if isinstance(a, unreal.MaterialInterface):
                dump_props(a, p)
                try:
                    sp = MEL.get_scalar_parameter_names(a)
                    vp = MEL.get_vector_parameter_names(a)
                    tp = MEL.get_texture_parameter_names(a)
                    log(f"   scalar params: {[str(x) for x in sp]}")
                    log(f"   vector params: {[str(x) for x in vp]}")
                    log(f"   texture params: {[str(x) for x in tp]}")
                    for n in sp:
                        try:
                            log(f"     scalar {n} = {MEL.get_material_default_scalar_parameter_value(a, n)}")
                        except Exception as exc:  # noqa: BLE001
                            log(f"     scalar {n} err {exc}")
                    for n in vp:
                        try:
                            v = MEL.get_material_default_vector_parameter_value(a, n)
                            log(f"     vector {n} = ({v.r:.3f}, {v.g:.3f}, {v.b:.3f}, {v.a:.3f})")
                        except Exception as exc:  # noqa: BLE001
                            log(f"     vector {n} err {exc}")
                    for n in tp:
                        try:
                            t = MEL.get_material_default_texture_parameter_value(a, n)
                            log(f"     texture {n} = {t.get_path_name() if t else None}")
                        except Exception as exc:  # noqa: BLE001
                            log(f"     texture {n} err {exc}")
                    try:
                        sts = MEL.get_statistics(a)
                        log(f"   stats: {sts}")
                    except Exception as exc:  # noqa: BLE001
                        log(f"   stats err {exc}")
                except Exception as exc:  # noqa: BLE001
                    log(f"   param enumeration failed: {exc}")
        except Exception:  # noqa: BLE001
            log(traceback.format_exc())

    # VolumetricCloud / actors CDO defaults
    for cls_name in ("VolumetricCloud", "VolumetricCloudComponent", "SkyAtmosphereComponent", "DirectionalLightComponent", "SkyLightComponent"):
        try:
            cls = unreal.load_class(None, f"/Script/Engine.{cls_name}")
            if cls is None:
                log(f"class {cls_name}: NOT FOUND")
                continue
            cdo = unreal.get_default_object(cls)
            dump_props(cdo, f"CDO {cls_name}")
        except Exception:  # noqa: BLE001
            log(traceback.format_exc())
    OUT.write_text("\n".join(LINES), encoding="utf-8")
    log("done")


try:
    main()
except Exception:
    log(traceback.format_exc())
    OUT.write_text("\n".join(LINES), encoding="utf-8")
    raise
