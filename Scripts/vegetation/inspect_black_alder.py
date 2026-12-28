"""
Phase 1 probe for the Black Alder pack (Content/BlackAlder, read-only).

Run headless through the UE 5.9 editor commandlet:

    powershell -ExecutionPolicy Bypass -File Scripts\\vegetation\\run_ue_python.ps1 ^
        -Script Scripts\\vegetation\\inspect_black_alder.py -LogName alder_inspect -NoRendering

Writes Saved/Logs/alder_pack_report.json and logs a short summary. The probe reads (never edits)
the pack and reports:
  * every SM_BlackAlder_* mesh: bounds (height / crown width), triangle count per LOD, vertex
    count, Nanite flag, mesh distance field flag, material slots -> assigned MIs;
  * LOD screen sizes are implicit (auto LOD); LOD triangle lists show the LOD0..LOD6 budget;
  * every Black Alder material: parent chain up to /Game/MSPresets masters, instance scalar /
    vector / texture parameters and static switches;
  * the master material MA_Foliage (SimpleWind) vs the PivotPainter MAIs: which parameters /
    static switches (Animate Foliage, Advanced Wind, PerInstanceRandom, Seasons, ...) are active;
  * Material Parameter Collections on the machine: /Game/MSPresets/MS_Foliage_Material/
    MaterialParameterCollection/MPC_GlobalFoliageActor (drives MF_SimpleWind / MF_WindGust),
    /Game/Vegetation/MPC_ExoWind (Exo wind subsystem) and the Frostscape collection;
  * texture resolutions and max-texture-size caps of the 8K pack textures.

Optional OBJ export for trunk radius measurement is intentionally NOT part of this probe (it
takes ~2 minutes for all 20 meshes); the measured trunk radii are baked into
Source/ExoWorld/Trees/ExoTreeRegistry.cpp and documented in TREES_ALDER.md.
"""
import unreal, json, os

EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary

MESH_ROOT = "/Game/BlackAlder/Geometry/SimpleWind"
MAT_ROOTS = ["/Game/BlackAlder/Materials/SimpleWind", "/Game/BlackAlder/Materials/PivotPainter"]
MPC_PATHS = [
    "/Game/MSPresets/MS_Foliage_Material/MaterialParameterCollection/MPC_GlobalFoliageActor",
    "/Game/Vegetation/MPC_ExoWind",
    "/Game/Frostscape/WorldSettings/MPC_GlobalWind",
]
KEY_SWITCHES = ["Animate Foliage", "Advanced Wind", "PerControls", "Advanced Controls", "Basic Controls",
                "PerInstanceRandom", "Impostor", "Plant", "TwoSided Leaves", "DefaultLit Trunk",
                "Distance Based  Opacity", "Seasons", "Winter", "ColorVariations"]

report = {"meshes": [], "materials": [], "mpcs": [], "textures": []}


def get_switches(mi):
    out = {}
    for s in KEY_SWITCHES:
        try:
            out[s] = bool(MEL.get_material_instance_static_switch_parameter_value(mi, s))
        except Exception:
            pass
    return out


def inspect_mesh(path):
    m = EAL.load_asset(path)
    if not m:
        return None
    b = m.get_bounds()
    entry = {
        "path": path,
        "height_cm": round(b.box_extent.z * 2.0, 1),
        "width_x_cm": round(b.box_extent.x * 2.0, 1),
        "width_y_cm": round(b.box_extent.y * 2.0, 1),
        "origin": [round(b.origin.x, 1), round(b.origin.y, 1), round(b.origin.z, 1)],
        "num_lods": m.get_num_lods(),
        "tris_per_lod": [m.get_num_triangles(i) for i in range(m.get_num_lods())],
        "sections_per_lod": [m.get_num_sections(i) for i in range(m.get_num_lods())],
        "nanite": bool(m.get_editor_property("nanite_settings").get_editor_property("enabled")),
        "mesh_distance_field": bool(m.get_editor_property("generate_mesh_distance_field")),
        "materials": [],
    }
    for sm in m.get_editor_property("static_materials"):
        mi = sm.get_editor_property("material_interface")
        entry["materials"].append({
            "slot": str(sm.get_editor_property("material_slot_name")),
            "material": mi.get_path_name() if mi else None,
        })
    return entry


def inspect_material(path, chain=None):
    mi = EAL.load_asset(path)
    if not mi:
        return None
    info = {"path": path, "class": mi.get_class().get_name()}
    if isinstance(mi, unreal.MaterialInstance):
        parent = mi.get_editor_property("parent")
        info["parent"] = parent.get_path_name() if parent else None
        info["scalars"] = {}
        try:
            for v in mi.get_editor_property("scalar_parameter_values"):
                info["scalars"][str(v.get_editor_property("parameter_info").get_editor_property("name"))] = round(float(v.get_editor_property("parameter_value")), 4)
        except Exception:
            pass
        info["textures"] = {}
        try:
            for v in mi.get_editor_property("texture_parameter_values"):
                t = v.get_editor_property("parameter_value")
                info["textures"][str(v.get_editor_property("parameter_info").get_editor_property("name"))] = t.get_path_name() if t else None
        except Exception:
            pass
        if isinstance(mi, unreal.MaterialInstanceConstant):
            info["switches"] = get_switches(mi)
        if parent and isinstance(parent, unreal.Material):
            info["parent_master"] = parent.get_path_name()
            info["parent_master_scalar_params"] = sorted(str(n) for n in MEL.get_scalar_parameter_names(parent))
            info["parent_master_static_switches"] = sorted(str(n) for n in MEL.get_static_switch_parameter_names(parent))
    return info


# ---- meshes
for p in sorted(EAL.list_assets(MESH_ROOT, recursive=False, include_folder=False)):
    try:
        e = inspect_mesh(p)
        if e:
            report["meshes"].append(e)
    except Exception as ex:
        report["meshes"].append({"path": p, "error": str(ex)})

# ---- materials
for root in MAT_ROOTS:
    for p in sorted(EAL.list_assets(root, recursive=True, include_folder=False)):
        if "/MI_" not in p and "/MAI_" not in p:
            continue
        try:
            e = inspect_material(p)
            if e:
                report["materials"].append(e)
        except Exception as ex:
            report["materials"].append({"path": p, "error": str(ex)})

# ---- MPCs
for p in MPC_PATHS:
    mpc = EAL.load_asset(p)
    if not mpc:
        continue
    d = {"path": p, "scalars": {}, "vectors": {}}
    for sp in mpc.get_editor_property("scalar_parameters"):
        d["scalars"][str(sp.get_editor_property("parameter_name"))] = round(float(sp.get_editor_property("default_value")), 4)
    for vp in mpc.get_editor_property("vector_parameters"):
        v = vp.get_editor_property("default_value")
        d["vectors"][str(vp.get_editor_property("parameter_name"))] = [round(v.r, 3), round(v.g, 3), round(v.b, 3), round(v.a, 3)]
    report["mpcs"].append(d)

# ---- key wind function usage on MA_Foliage (expression scan, read-only)
try:
    master = EAL.load_asset("/Game/MSPresets/MS_Foliage_Material/MasterMaterials/MA_Foliage")
    exprs = MEL.get_material_expressions(master)
    calls = []
    for e in exprs:
        if e and e.get_class().get_name() == "MaterialExpressionMaterialFunctionCall":
            fn = e.get_editor_property("material_function")
            if fn:
                calls.append(fn.get_path_name())
    report["ma_foliage_function_calls"] = calls
    report["ma_foliage_defaults"] = {s: bool(MEL.get_material_default_static_switch_parameter_value(master, s)) for s in KEY_SWITCHES}
except Exception as ex:
    report["ma_foliage_error"] = str(ex)

# ---- textures (name + resolution + max size of the non-impostor set)
for p in sorted(EAL.list_assets("/Game/BlackAlder/Textures", recursive=True, include_folder=False)):
    if "/Impostor/" in p:
        continue
    try:
        t = EAL.load_asset(p)
        if not t:
            continue
        report["textures"].append({
            "path": p,
            "size": [t.blueprint_get_size_x(), t.blueprint_get_size_y()],
            "srgb": bool(t.get_editor_property("srgb")),
            "max_texture_size": int(t.get_editor_property("max_texture_size")),
        })
    except Exception as ex:
        report["textures"].append({"path": p, "error": str(ex)})

out = os.path.join(unreal.Paths.project_saved_dir(), "Logs", "alder_pack_report.json")
with open(out, "w", encoding="utf-8") as fh:
    json.dump(report, fh, indent=1, ensure_ascii=False)
unreal.log("ALDER_INSPECT_DONE meshes=%d materials=%d mpcs=%d -> %s" % (len(report["meshes"]), len(report["materials"]), len(report["mpcs"]), out))
