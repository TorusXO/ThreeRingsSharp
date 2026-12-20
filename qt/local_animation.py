"""Blender worker for animated interchange files supplied through Models."""
import argparse
import json
import math
from pathlib import Path
import re
import sys

import bpy
from mathutils import Matrix


def load_rig(path, *, catalog=False):
    if path.suffix.lower() == ".blend":
        bpy.ops.wm.open_mainfile(filepath=str(path), load_ui=False, use_scripts=False)
        if bpy.data.version[:2] > bpy.app.version[:2]:
            raise ValueError(f"{path.name} needs Blender {bpy.data.version[0]}.{bpy.data.version[1]} or newer.")
    else:
        bpy.ops.wm.read_factory_settings(use_empty=True)
        if path.suffix.lower() == ".fbx":
            bpy.ops.import_scene.fbx(filepath=str(path), use_anim=True, anim_offset=0.0)
        else:
            bpy.ops.import_scene.gltf(filepath=str(path), disable_bone_shape=True)
    if bpy.context.object and bpy.context.object.mode != "OBJECT":
        bpy.ops.object.mode_set(mode="OBJECT")
    rigs = [obj for obj in bpy.context.scene.objects if obj.type == "ARMATURE"]
    if catalog and len(rigs) != 1:
        return None
    if len(rigs) != 1:
        raise ValueError(f"{path.name} needs one armature. Found {len(rigs)}.")
    rig = rigs[0]
    rig.animation_data_create()
    return rig


def pose_channels(action, rig=None):
    def matches(curve):
        if not curve.data_path.startswith("pose.bones["):
            return False
        if rig is None:
            return True
        try:
            rig.path_resolve(curve.data_path, False)
        except (ValueError, KeyError):
            return False
        return bool(curve.keyframe_points or curve.sampled_points or curve.modifiers)

    if getattr(action, "is_action_layered", False):
        for layer in action.layers:
            for strip in layer.strips:
                for bag in strip.channelbags:
                    if any(matches(c) for c in bag.fcurves):
                        yield bag.slot_handle
    elif any(matches(c) for c in action.fcurves):
        yield None


def exportable_action(rig, action):
    # A file may include unrelated actions saved for another armature.
    if len(set(pose_channels(action))) != 1:
        return False
    return bool(set(pose_channels(action, rig)))


def activate(rig, action):
    data = rig.animation_data
    data.action = None
    data.use_nla = False
    for bone in rig.pose.bones:
        bone.matrix_basis = Matrix.Identity(4)
    data.action = action
    handles = set(pose_channels(action))
    if len(handles) != 1:
        raise ValueError(f"{action.name} requires a single skeletal action slot.")
    handle = handles.pop()
    if handle is not None:
        data.action_slot = next(slot for slot in action.slots if slot.handle == handle)
    bpy.context.scene.frame_set(math.floor(action.frame_range[0]))


def match_bones(source, target, map_file):
    def key(name):
        return re.sub(r"[^a-z0-9]", "", name.split(":")[-1].lower())

    overrides = json.loads(map_file.read_text(encoding="utf-8-sig")) if map_file else {}
    if not isinstance(overrides, dict):
        raise ValueError("The bone map must be a JSON object of source and target names.")
    for src, dst in overrides.items():
        if src not in source or dst not in target:
            raise ValueError(f"Unknown bone in mapping {src!r} to {dst!r}.")
    lookup = {}
    for name in target:
        lookup.setdefault(key(name), []).append(name)
    mapping = {}
    for name in source:
        matches = lookup.get(key(name), [])
        dest = overrides.get(name, name if name in target else None)
        if not dest and len(matches) == 1:
            dest = matches[0]
        if dest:
            if dest in mapping:
                raise ValueError(f"Multiple source bones map to {dest}.")
            mapping[dest] = name
    if not mapping:
        raise ValueError("No matching bone names. Supply a source-to-target JSON bone map.")
    return mapping


def sample(rig, action):
    activate(rig, action)
    start, end = action.frame_range
    frames = []
    for frame in range(math.floor(start), math.ceil(end) + 1):
        bpy.context.scene.frame_set(frame)
        pose = {}
        for bone in rig.pose.bones:
            rest = bone.bone.matrix_local
            rotation = bone.matrix.to_quaternion() @ rest.to_quaternion().inverted()
            translation = rest.to_quaternion() @ bone.location
            pose[bone.name] = (rotation, translation)
        frames.append((frame, pose))
    return frames


def bake(rig, name, frames, mapping, scale):
    action = bpy.data.actions.new(name)
    action.use_fake_user = True
    data = rig.animation_data
    data.use_nla = False
    data.action = action
    bones = sorted(rig.pose.bones, key=lambda b: len(b.parent_recursive))
    for bone in bones:
        bone.matrix_basis = Matrix.Identity(4)
        if bone.name in mapping:
            bone.rotation_mode = "QUATERNION"
    for frame, pose in frames:
        rotations = {}
        for bone in bones:
            parent = rotations[bone.parent.name] if bone.parent else Matrix.Identity(3).to_quaternion()
            if bone.name not in mapping:
                rotations[bone.name] = parent
                continue
            rotation, translation = pose[mapping[bone.name]]
            rest = bone.bone.matrix_local.to_quaternion()
            q = rest.inverted() @ parent.inverted() @ rotation @ rest
            if q.dot(bone.rotation_quaternion) < 0:
                q.negate()
            bone.rotation_quaternion = q
            bone.keyframe_insert("rotation_quaternion", frame=frame, group=bone.name)
            if not bone.parent or bone.name.lower() in {"pelvis", "hips", "root"}:
                bone.location = (rest.inverted() @ translation) * scale
                bone.keyframe_insert("location", frame=frame, group=bone.name)
            rotations[bone.name] = rotation
    return action


def height(rig):
    # FBX import infers tail lengths. Only joint origins survive a round trip reliably.
    points = [bone.head_local.z for bone in rig.data.bones]
    return max(points) - min(points) or 1.0


def export_fbx(rig, actions, folder):
    folder.mkdir(exist_ok=True)
    scene = bpy.context.scene
    bpy.ops.object.select_all(action="DESELECT")
    rig.select_set(True)
    bpy.context.view_layer.objects.active = rig
    for index, action in enumerate(actions, 1):
        activate(rig, action)
        scene.frame_start = math.floor(action.frame_range[0])
        scene.frame_end = math.ceil(action.frame_range[1])
        slug = re.sub(r"[^a-zA-Z0-9_-]+", "_", action.name)[:60]
        path = folder / f"{index:03d}-{slug}.fbx"
        bpy.ops.export_scene.fbx(filepath=str(path), use_selection=True, object_types={"ARMATURE"},
                                 add_leaf_bones=False, bake_anim=True, bake_anim_use_all_actions=False,
                                 bake_anim_use_nla_strips=False, bake_anim_simplify_factor=0)
        if not path.is_file():
            raise RuntimeError(f"Missing FBX for {action.name}")


def run(args):
    rig = load_rig(args.source, catalog=args.catalog or args.model)
    actions = [a for a in bpy.data.actions if rig is not None and exportable_action(rig, a)]
    if args.catalog:
        print("TRS_ANIMATION_CATALOG:" + json.dumps([a.name for a in actions]), flush=True)
        return
    if args.clip:
        actions = [a for a in actions if a.name == args.clip]
    if not actions and not args.model:
        raise ValueError("No matching skeletal animation in the selected file.")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    report = {"source": str(args.source), "issues": []}
    if args.model:
        # Preserve the supplied scene, including NLA, secondary rigs and unassigned actions.
        for action in bpy.data.actions:
            action.use_fake_user = True
    elif args.target:
        fps = bpy.context.scene.render.fps, bpy.context.scene.render.fps_base
        names = list(rig.data.bones.keys())
        source_height = height(rig)
        samples = [(a.name, sample(rig, a)) for a in actions]
        rig = load_rig(args.target)
        mapping = match_bones(names, list(rig.data.bones.keys()), args.map)
        if len(mapping) < len(names):
            report["issues"].append(f"Matched {len(mapping)} of {len(names)} source bones.")
        report["target"] = str(args.target)
        report["target_to_source"] = mapping
        scene = bpy.context.scene
        scene.render.fps, scene.render.fps_base = fps
        if rig.animation_data.action:
            rig.animation_data.action.use_fake_user = True
        scale = height(rig) / source_height
        actions = [bake(rig, name, frames, mapping, scale) for name, frames in samples]
    else:
        for action in actions:
            action.use_fake_user = True
        for action in list(bpy.data.actions):
            if action not in actions and set(pose_channels(action)):
                bpy.data.actions.remove(action, do_unlink=True)
        if args.rig_only:
            for obj in list(bpy.context.scene.objects):
                if obj != rig and obj.type == "MESH":
                    bpy.data.objects.remove(obj, do_unlink=True)
            bpy.data.orphans_purge(do_recursive=True)
    if args.fbx and actions:
        export_fbx(rig, actions, args.output.parent / "fbx")
    scene = bpy.context.scene
    if actions and (not args.model or not (rig.animation_data.action or rig.animation_data.nla_tracks)):
        activate(rig, actions[0])
        scene.frame_start = math.floor(actions[0].frame_range[0])
        scene.frame_end = math.ceil(actions[0].frame_range[1])
        scene.frame_set(scene.frame_start)
    meshes = [obj.data for obj in scene.objects if obj.type == "MESH"]
    report["armatures"] = {o.name: len(o.data.bones) for o in scene.objects if o.type == "ARMATURE"}
    report.update(actions=[a.name for a in actions], mesh_instances=len(meshes),
                  unique_meshes=len(set(meshes)), unique_images=len([i for i in bpy.data.images if i.users and i.type != "RENDER_RESULT"]))
    bpy.ops.file.pack_all()
    bpy.context.preferences.filepaths.save_version = 0
    bpy.ops.wm.save_as_mainfile(filepath=str(args.output), compress=True, relative_remap=False)
    if args.glb:
        # Keep the target's existing library in the .blend, but export only the requested motion.
        for action in list(bpy.data.actions):
            if not args.model and action not in actions and set(pose_channels(action)):
                bpy.data.actions.remove(action, do_unlink=True)
        path = args.output.with_suffix(".glb")
        bpy.ops.export_scene.gltf(filepath=str(path), export_format="GLB", export_animations=True,
                                  export_frame_range=False)
        if not path.is_file():
            raise RuntimeError("GLB export failed.")
    (args.output.parent / "scene-report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"Exported {len(report['armatures'])} armatures and {len(actions)} compatible actions")


parser = argparse.ArgumentParser()
parser.add_argument("source", type=Path)
parser.add_argument("output", type=Path, nargs="?")
parser.add_argument("--target", type=Path)
parser.add_argument("--map", type=Path)
parser.add_argument("--clip")
for switch in ("catalog", "fbx", "glb", "rig-only", "model"):
    parser.add_argument("--" + switch, action="store_true")
run(parser.parse_args(sys.argv[sys.argv.index("--") + 1:]))
