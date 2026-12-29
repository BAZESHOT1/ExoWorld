# Inspect the Survival Character reference pose: facing axis, arm/hand/leg bone transforms, bone parents.
import unreal

LINES = []


def P(s):
    LINES.append(str(s))


def safe(fn, default=None):
    try:
        return fn()
    except Exception as e:
        return default


skel = unreal.load_asset('/Game/Survival_Character/Meshes/SKEL_Survival_Character')
ref = safe(lambda: skel.get_reference_pose())
P('ref class: %s' % type(ref).__name__)
P('ref dir: %s' % [a for a in dir(ref) if not a.startswith('_')])
names = [str(n) for n in safe(lambda: ref.get_bone_names(), [])]
P('bones: %d' % len(names))
key = ['root', 'pelvis', 'spine_01', 'spine_02', 'spine_03', 'spine_04', 'spine_05', 'neck_01', 'neck_02', 'head',
       'clavicle_l', 'upperarm_l', 'lowerarm_l', 'hand_l', 'middle_01_l',
       'clavicle_r', 'upperarm_r', 'lowerarm_r', 'hand_r', 'index_01_r', 'index_02_r', 'index_03_r', 'middle_01_r', 'middle_02_r', 'middle_03_r',
       'thumb_01_r', 'thumb_02_r', 'thumb_03_r', 'pinky_01_r', 'ring_01_r',
       'thigh_l', 'calf_l', 'foot_l', 'ball_l', 'thigh_r', 'calf_r', 'foot_r', 'ball_r', 'backpack']
for sp_name, sp in (('LOCAL', 0), ('WORLD', 1)):
    for bn in key:
        if bn not in names:
            continue
        try:
            t = ref.get_bone_pose(bn, sp)
            if t is None:
                break
            tr = t.translation
            ro = t.rotation.rotator()
            P('  [%s] %-12s pos=(%7.2f,%7.2f,%7.2f) rot(pitch=%6.1f yaw=%6.1f roll=%6.1f)' % (sp_name.replace('AnimPoseSpaces', ''), bn, tr.x, tr.y, tr.z, ro.pitch, ro.yaw, ro.roll))
        except Exception as e:
            P('  %s: ERR %s' % (bn, e))
            break

# parent map for key bones
try:
    rp = skel.get_editor_property('reference_pose')
    P('reference_pose prop: %s' % type(rp).__name__)
except Exception as e:
    P('reference_pose prop ERR %s' % e)

# weight check: which bones do the vertices use? not exposed; skip.
# anim clip info
for p in ['/Game/Survival_Character/Demo/Characters/Mannequins/Animations/Manny/MM_Idle',
          '/Game/Survival_Character/Demo/Characters/Mannequins/Animations/Manny/MM_Walk_InPlace',
          '/Game/Survival_Character/Demo/Characters/Mannequins/Animations/Manny/MM_Run_Fwd',
          '/Game/Survival_Character/Demo/Characters/Mannequins/Animations/Manny/MM_Jump',
          '/Game/Survival_Character/Demo/Characters/Mannequins/Animations/Manny/MM_Fall_Loop',
          '/Game/Survival_Character/Demo/Characters/Mannequins/Animations/Manny/MM_Land']:
    a = unreal.load_asset(p)
    if a:
        P('anim %s len=%.3f loop=%s skel=%s' % (p.split('/')[-1], a.get_play_length(), safe(lambda: a.get_editor_property('loop')), a.get_skeleton().get_name() if a.get_skeleton() else None))

open(r'C:\Users\vital\OneDrive\Desktop\ExoWorld\SourceArt\Characters\QA\survival_pose.txt', 'w', encoding='utf-8').write('\n'.join(LINES))
unreal.log('[ExoPose] DONE %d lines' % len(LINES))
