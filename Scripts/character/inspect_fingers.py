# Dump the finger bone hierarchy of SKEL_Survival_Character (right arm chain) for the first-person finger posing code.
import unreal

LINES = []


def P(s):
    LINES.append(str(s))


def safe(fn, default=None):
    try:
        return fn()
    except Exception as e:
        return default


skm = unreal.load_asset('/Game/Survival_Character/Meshes/SK_Survival_Character')
skel = unreal.load_asset('/Game/Survival_Character/Meshes/SKEL_Survival_Character')
ref = safe(lambda: skel.get_reference_pose())
names = [str(n) for n in safe(lambda: ref.get_bone_names(), [])]
P('bones: %d' % len(names))

# try to find a parent-query API
parent_fns = []
for obj, label in ((skm, 'skm'), (skel, 'skel')):
    for fn_name in ('get_bone_parent', 'get_bone_children', 'find_bone_index', 'get_ref_bone_pose'):
        if hasattr(obj, fn_name):
            parent_fns.append('%s.%s' % (label, fn_name))
P('apis: %s' % parent_fns)
try:
    P('doc get_bone_parent: %s' % skm.get_bone_parent.__doc__)
except Exception as e:
    P('no doc: %s' % e)

# try to get parent for hand_r
for arg in ('hand_r', FName if False else 'hand_r'):
    try:
        P('skm.get_bone_parent(hand_r) -> %s' % skm.get_bone_parent(arg))
        break
    except Exception as e:
        P('get_bone_parent err: %s' % e)

# fallback: parse the skeleton's bone tree via the AnimPose ref transforms? Just print the names of arm/finger bones.
arm = [n for n in names if any(k in n.lower() for k in ('thumb', 'index', 'middle', 'ring', 'pinky', 'hand_', 'lowerarm', 'upperarm'))]
P('arm/finger bones (%d):' % len(arm))
for n in names:
    if n in arm:
        P('  ' + n)

# Probe AnimPose ref pose accessors for local transforms of finger bones
for fn in ('get_ref_bone_pose', 'get_ref_pose_relative_transform', 'get_relative_transform', 'get_bone_pose'):
    f = getattr(ref, fn, None)
    if f is None:
        P('%s: missing' % fn)
        continue
    P('%s doc: %s' % (fn, (f.__doc__ or '').replace('\n', ' | ')[:300]))
    for call in (lambda: f('hand_r'), lambda: f('hand_r', 0), lambda: f('hand_r', unreal.AnimPoseSpaces.LOCAL)):
        try:
            r = call()
            P('  %s -> %s' % (fn, r))
            break
        except Exception as e:
            P('  %s err: %s' % (fn, str(e)[:140]))

open(r'C:\Users\vital\OneDrive\Desktop\ExoWorld\SourceArt\Characters\QA\survival_fingers.txt', 'w', encoding='utf-8').write('\n'.join(LINES))
unreal.log('[ExoFingers] DONE %d lines' % len(LINES))
