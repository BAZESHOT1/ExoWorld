"""
Builds the derived Black Alder material instances under /Game/Trees (Stage 4, Agent ALDER).

Why: the pack's SimpleWind MIs drive MF_SimpleWind (SimpleGrassWind + MF_WindGust) at grass /
storm strength - the trunk-containing `Tileable` slot and the leaf slots all wobble quickly,
which reads as a whole-tree tremble. We keep the pack look (same parent chain up to
/Game/MSPresets/.../MA_Foliage, same 8K textures) and only override the `Wind Animation Strength`
scalar on derived children so that trunks stay still and the canopy sways slowly and gently.

The C++ side (Source/ExoWorld/Trees/ExoTreeMaterials.cpp) overrides the mesh slots by name:
  Tileable         -> /Game/Trees/MI_Alder_Tileable_Calm
  Decoration       -> /Game/Trees/MI_Alder_Decoration_Calm
  TwoSided         -> /Game/Trees/MI_Alder_TwoSided_Calm
  TwoSided_Sapling -> /Game/Trees/MI_Alder_Sapling_Calm
`Trunk` slots keep the pack MI_BlackAlder_Trunk_01/02 (Animate Foliage = false, no WPO).

Run headless:
  powershell -ExecutionPolicy Bypass -File Scripts\\vegetation\\run_ue_python.ps1 ^
      -Script Scripts\\vegetation\\build_alder_assets.py -LogName alder_assets -NoRendering

Idempotent: re-running updates the scalar overrides of the existing derived MIs.
"""
import unreal

AT = unreal.AssetToolsHelpers.get_asset_tools()
MEL = unreal.MaterialEditingLibrary()
EAL = unreal.EditorAssetLibrary

DEST = "/Game/Trees"
PACK = "/Game/BlackAlder/Materials/SimpleWind"

# (asset name, parent MI in the pack, Wind Animation Strength override)
DERIVED = [
    ("MI_Alder_Tileable_Calm", PACK + "/MI_BlackAlder_Tileable", 0.06),
    ("MI_Alder_Decoration_Calm", PACK + "/MI_BlackAlder_Decoration", 0.25),
    ("MI_Alder_TwoSided_Calm", PACK + "/MI_BlackAlder_TwoSided", 0.45),
    ("MI_Alder_Sapling_Calm", PACK + "/MI_BlackAlder_Sapling_TwoSided", 0.30),
]

made = 0
for name, parent_path, wind in DERIVED:
    path = DEST + "/" + name
    parent = EAL.load_asset(parent_path)
    if not parent:
        unreal.log_error("ALDER_ASSET missing parent " + parent_path)
        continue
    if EAL.does_asset_exist(path):
        mi = EAL.load_asset(path)
    else:
        factory = unreal.MaterialInstanceConstantFactoryNew()
        mi = AT.create_asset(name, DEST, unreal.MaterialInstanceConstant, factory)
    if not mi:
        unreal.log_error("ALDER_ASSET could not create " + path)
        continue
    MEL.set_material_instance_parent(mi, parent)
    MEL.set_material_instance_scalar_parameter_value(mi, "Wind Animation Strength", wind)
    EAL.save_loaded_asset(mi, False)
    made += 1
    unreal.log("ALDER_ASSET %s parent=%s WindAnimationStrength=%.3f" % (path, parent.get_path_name(), wind))

unreal.log("ALDER_ASSETS_DONE built=%d/%d" % (made, len(DERIVED)))
