# Inspect the user-supplied /Game/Survival_Character asset (skeletal meshes, skeleton, animations, materials, maps).
import unreal, os

LINES = []
def P(s):
    LINES.append(str(s))

def safe(fn, default=None):
    try:
        return fn()
    except Exception as e:
        return default

root = '/Game/Survival_Character'
assets = unreal.EditorAssetLibrary.list_assets(root, recursive=True, include_folder=False)
P('TOTAL ASSETS: %d' % len(assets))
by_class = {}
for a in assets:
    obj = unreal.load_asset(a)
    cls = obj.get_class().get_name() if obj else 'None'
    by_class.setdefault(cls, []).append(a)
for cls in sorted(by_class.keys()):
    P('CLASS %-28s %d' % (cls, len(by_class[cls])))
P('')

def describe_skeleton(sk, label):
    if not sk:
        P('%s: <none>' % label); return
    P('%s: %s' % (label, sk.get_path_name()))
    ref = safe(lambda: sk.get_reference_pose())
    names = []
    if ref is not None:
        try:
            names = [str(n) for n in ref.get_bone_names()]
        except Exception as e:
            names = []
    P('  bones: %d' % len(names))
    if names:
        P('  first: %s' % ', '.join(names[:14]))
        key = [n for n in names if any(k in n.lower() for k in ('hand', 'arm', 'clav', 'spine', 'pelvis', 'thigh', 'calf', 'foot', 'head', 'neck', 'root', 'hip'))]
        P('  key bones: %s' % ', '.join(key[:60]))
    return set(names)

def describe_sk(path):
    skm = unreal.load_asset(path)
    if not skm:
        P('%s: <missing>' % path); return None
    P('=== %s (%s)' % (path, skm.get_class().get_name()))
    skel = safe(lambda: skm.get_editor_property('skeleton'))
    P('  skeleton: %s' % (skel.get_path_name() if skel else '<none>'))
    mats = safe(lambda: [(str(m.get_editor_property('material_slot_name')), m.get_editor_property('material_interface').get_name() if m.get_editor_property('material_interface') else 'None') for m in skm.get_editor_property('materials')], [])
    P('  material slots (%d): %s' % (len(mats), ', '.join('%s=%s' % (a, b) for a, b in mats)))
    b = safe(lambda: skm.get_bounds())
    if b is not None:
        P('  bounds origin=(%.1f,%.1f,%.1f) extent=(%.1f,%.1f,%.1f)' % (b.origin.x, b.origin.y, b.origin.z, b.box_extent.x, b.box_extent.y, b.box_extent.z))
    phys = safe(lambda: skm.get_editor_property('physics_asset'))
    P('  physics: %s' % (phys.get_path_name() if phys else '<none>'))
    mesh = safe(lambda: skm.get_editor_property('mesh'))
    return skm

surv = describe_sk('/Game/Survival_Character/Meshes/SK_Survival_Character')
for part in ['Body', 'Body_Parts', 'Jacket', 'Jeans', 'Shoes', 'Gloves', 'Backpack']:
    describe_sk('/Game/Survival_Character/Meshes/Modular_Parts/SK_Survival_Character_%s' % part)

P('')
skel = safe(lambda: unreal.load_asset('/Game/Survival_Character/Meshes/SKEL_Survival_Character'))
P('=== skeleton asset')
names_surv = describe_skeleton(skel, 'SKEL_Survival_Character')
for p in ['/Game/Survival_Character/Demo/Characters/Mannequins/Meshes/SKM_Manny_Skeleton', '/Game/Survival_Character/Demo/Characters/Mannequins/Meshes/SKM_Manny', '/Game/Survival_Character/Demo/Characters/Mannequins/Meshes/SKM_Manny_Simple']:
    a = unreal.load_asset(p)
    P('%s -> %s' % (p, a.get_class().get_name() if a else '<missing>'))
manny_skel = safe(lambda: unreal.load_asset('/Game/Survival_Character/Demo/Characters/Mannequins/Meshes/SKM_Manny_Skeleton'))
names_manny = describe_skeleton(manny_skel, 'SKM_Manny_Skeleton') if manny_skel else None
if manny_skel and skel:
    same = safe(lambda: skel.get_path_name() == manny_skel.get_path_name(), False)
    compat = safe(lambda: skel.is_compatible(manny_skel))
    P('survival skeleton same as manny: %s  compatible(IsCompatible): %s' % (same, compat))
    if names_surv and names_manny:
        only_s = sorted(names_surv - names_manny)
        only_m = sorted(names_manny - names_surv)
        P('bones only in survival (%d): %s' % (len(only_s), ', '.join(only_s[:30])))
        P('bones only in manny (%d): %s' % (len(only_m), ', '.join(only_m[:30])))

P('')
P('=== animations')
for a in by_class.get('AnimSequence', []) + by_class.get('AnimMontage', []) + by_class.get('BlendSpace', []) + by_class.get('BlendSpace1D', []) + by_class.get('AnimBlueprint', []):
    obj = unreal.load_asset(a)
    sk = safe(lambda: obj.get_editor_property('skeleton'))
    length = safe(lambda: obj.get_editor_property('sequence_length'))
    loop = safe(lambda: obj.get_editor_property('loop'))
    P('%s | %s | skeleton=%s | len=%s | loop=%s' % (a, obj.get_class().get_name() if obj else '?', sk.get_name() if sk else '-', length, loop))

P('')
P('=== skeletal meshes')
for a in by_class.get('SkeletalMesh', []):
    obj = unreal.load_asset(a)
    sk = safe(lambda: obj.get_editor_property('skeleton'))
    P('%s | skeleton=%s' % (a, sk.get_name() if sk else '-'))

P('')
P('=== materials')
for a in by_class.get('MaterialInstanceConstant', []) + by_class.get('Material', []) + by_class.get('MaterialInstance', []):
    P(a)

out = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'SourceArt', 'Characters', 'QA', 'survival_inspect.txt')
out = os.path.normpath(out)
os.makedirs(os.path.dirname(out), exist_ok=True)
with open(out, 'w', encoding='utf-8') as f:
    f.write('\n'.join(LINES))
unreal.log('SURVIVAL_INSPECT_DONE -> ' + out)
