"""Open the original TRS export in Blender and publish the requested formats."""
import argparse
import json
import math
from pathlib import Path
import re
import shutil
import struct
import sys

import bpy


def glb_animations(path):
    with path.open("rb") as stream:
        magic, version, _, length, kind = struct.unpack("<4sIIII", stream.read(20))
        if (magic, version, kind) != (b"glTF", 2, 0x4E4F534A):
            raise ValueError("The legacy exporter did not produce a glTF 2.0 binary.")
        document = json.loads(stream.read(length))
    return [clip.get("name", "") for clip in document.get("animations", [])
            if clip.get("channels")]


def export_fbx_clips(scene, clips, directory):
    directory.mkdir(exist_ok=True)
    tracks = []
    for obj in scene.objects:
        data = obj.animation_data
        if not data:
            continue
        data.action = None
        data.use_nla = True
        tracks.extend(data.nla_tracks)

    for index, name in enumerate(dict.fromkeys(clips), 1):
        strips = []
        for track in tracks:
            track.mute = track.name != name
            if not track.mute:
                strips.extend(track.strips)
        if not strips:
            raise ValueError(f"Blender did not create a track for {name}.")
        scene.frame_start = int(min(strip.frame_start for strip in strips))
        scene.frame_end = int(max(strip.frame_end for strip in strips))
        scene.frame_set(scene.frame_start)
        slug = re.sub(r"[^A-Za-z0-9_-]+", "_", name)[:60] or "clip"
        bpy.ops.export_scene.fbx(
            filepath=str(directory / f"{index:03d}-{slug}.fbx"), add_leaf_bones=False,
            bake_anim=True, bake_anim_use_all_actions=False, bake_anim_use_nla_strips=False,
            bake_anim_simplify_factor=0.0,
        )


def schedule_object_clips(scene, clips):
    """Give a rigless model a timeline with a named range for each assembled clip."""
    tracks = [track for obj in scene.objects if obj.animation_data
              for track in obj.animation_data.nla_tracks]
    for obj in scene.objects:
        if obj.animation_data:
            obj.animation_data.action = None
            obj.animation_data.use_nla = True
    start = 1
    for name in dict.fromkeys(clips):
        strips = [strip for track in tracks if track.name == name for strip in track.strips]
        if not strips:
            continue
        first = min(strip.frame_start for strip in strips)
        scene.timeline_markers.new(name, frame=start)
        for strip in strips:
            strip.extrapolation = "NOTHING"
            strip.frame_start += start - first
        for track in tracks:
            if track.name == name:
                track.mute = False
        start = math.ceil(max(strip.frame_end for strip in strips)) + 2
    scene.frame_start = 1
    scene.frame_end = max(1, start - 2)


def main(args):
    clips = glb_animations(args.source)
    if not clips:
        raise ValueError("The legacy exporter produced no animation channels.")
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=str(args.source), disable_bone_shape=True)
    scene = bpy.context.scene
    rigs = [obj for obj in scene.objects if obj.type == "ARMATURE"]
    if not bpy.data.actions:
        raise ValueError("The legacy GLB did not import with animation.")
    if args.rig_only:
        if not rigs:
            raise ValueError("This model animates its objects directly. Enable Attach selected model to export it.")
        for obj in list(scene.objects):
            if obj.type == "MESH":
                bpy.data.objects.remove(obj, do_unlink=True)
    for action in bpy.data.actions:
        action.use_fake_user = True
    scene.frame_start = min(int(action.frame_range[0]) for action in bpy.data.actions)
    scene.frame_end = max(int(action.frame_range[1]) for action in bpy.data.actions)
    if not rigs:
        schedule_object_clips(scene, clips)
    elif len(rigs) == 1:
        rig = rigs[0]
        data = rig.animation_data
        strips = {track.name: track.strips[0] for track in data.nla_tracks if track.strips} if data else {}
        first = next((strips[name] for name in clips if name in strips), None)
        if first is not None:
            data.action = first.action
            data.use_nla = False
        # The Action Editor follows the active object. Pose curves belong to the rig.
        for obj in bpy.context.selected_objects:
            obj.select_set(False)
        rig.select_set(True)
        bpy.context.view_layer.objects.active = rig
    scene.frame_set(scene.frame_start)
    bpy.ops.file.pack_all()
    bpy.context.preferences.filepaths.save_version = 0
    bpy.ops.wm.save_as_mainfile(filepath=str(args.output), compress=True, relative_remap=False)

    if args.glb:
        glb = args.output.with_suffix(".glb")
        if args.rig_only:
            bpy.ops.export_scene.gltf(filepath=str(glb), export_format="GLB")
        else:
            shutil.copyfile(args.source, glb)
    if args.fbx:
        export_fbx_clips(scene, clips, args.output.parent / "fbx")
    meshes = [obj.data for obj in scene.objects if obj.type == "MESH"]
    untextured = sorted({material.name for mesh in meshes for material in mesh.materials
                         if material and material.name.startswith("Untextured - ")})
    warnings = args.source.with_suffix(".warnings.json")
    failures = json.loads(warnings.read_text(encoding="utf-8")) if warnings.is_file() else {}
    skipped = dict.fromkeys(name for name in args.expected if name not in clips)
    skipped.update(failures)
    report = {
        "source": args.model,
        "issues": [f"The legacy exporter skipped {name}: {reason}" if reason else
                   f"The legacy exporter skipped {name}." for name, reason in skipped.items()]
                  + [f"No source texture was resolved for {name.removeprefix('Untextured - ')}."
                     for name in untextured],
        "actions": list(dict.fromkeys(clips)),
        "armatures": {rig.name: len(rig.data.bones) for rig in rigs},
        "animation_type": "skeletal" if rigs else "object hierarchy",
        "mesh_instances": len(meshes),
        "unique_meshes": len(set(meshes)),
        "unique_materials": len({material for mesh in meshes for material in mesh.materials if material}),
        "unique_images": len([image for image in bpy.data.images
                              if image.users and image.type != "RENDER_RESULT"]),
    }
    (args.output.parent / "scene-report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")


parser = argparse.ArgumentParser()
parser.add_argument("source", type=Path)
parser.add_argument("output", type=Path)
parser.add_argument("model")
parser.add_argument("--expected", action="append", default=[])
for option in ("rig-only", "fbx", "glb"):
    parser.add_argument("--" + option, action="store_true")
main(parser.parse_args(sys.argv[sys.argv.index("--") + 1:]))
