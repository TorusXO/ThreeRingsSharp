"""Bind a selected Clyde model scene to the original SK armature and Actions."""

import json
from pathlib import Path

import bpy
from mathutils import Matrix

from import_scene_blender import import_scene


def attach_model(model_bundle, rig, logical_bundle=None):
    data = json.loads(Path(model_bundle).read_text(encoding="utf-8"))
    source_path = data.get("source", "").replace("\\", "/").lower()
    default_bone = ("bone_helmet" if "/helm/" in source_path else
                    "bone_shield" if "/shield/" in source_path else
                    "bone_weapon_r" if any(part in source_path for part in ("/weapon/", "/sword/", "/gun/")) else
                    "Root")
    root = import_scene(model_bundle)
    if logical_bundle:
        root["trs_bundle"] = str(Path(logical_bundle).resolve())
    meshes = data["meshes"]
    bones = rig.data.bones
    action = rig.animation_data.action
    rig.animation_data.action = None
    bpy.context.scene.frame_set(1)
    bpy.context.view_layer.update()
    skinned = rigid = 0
    rigid_bind_checks = []
    attachment_fallbacks = []
    for obj in root.all_objects:
        if obj.type != "MESH":
            continue
        world = obj.matrix_world.copy()
        mesh_index = obj.get("trs_skin_mesh")
        if mesh_index is not None:
            source = meshes[int(mesh_index)]
            names = source["bones"]
            missing = sorted(set(names) - set(bones.keys()))
            if missing:
                raise ValueError(f"Selected model uses bones absent from the original SK rig: {missing}")
            groups = [obj.vertex_groups.new(name=name) for name in names]
            for vertex, (indices, weights) in enumerate(zip(source["boneIndices"], source["boneWeights"])):
                total = 0.0
                for raw_index, raw_weight in zip(indices, weights):
                    weight = float(raw_weight)
                    if weight <= 0:
                        continue
                    index = round(raw_index)
                    if abs(index - raw_index) > 0.0001 or not 0 <= index < len(groups):
                        raise ValueError(f"Invalid bone index on mesh {mesh_index} vertex {vertex}: {raw_index}")
                    groups[index].add([vertex], weight, "REPLACE")
                    total += weight
                if not 0.99 <= total <= 1.01:
                    raise ValueError(f"Invalid skin weight sum on mesh {mesh_index} vertex {vertex}: {total}")
            obj.parent = rig
            obj.matrix_world = world
            modifier = obj.modifiers.new("SK skin", "ARMATURE")
            modifier.object = rig
            skinned += 1
        else:
            instance = data["instances"][int(obj["trs_instance"])]
            target = obj.get("trs_bone") or default_bone
            if target not in bones:
                if default_bone not in bones:
                    raise ValueError(f"Selected model attachment bone is absent from the original SK rig: {target}")
                original_target = target
                target = default_bone
                # Nested equipment nodes such as mesh_helm are model-only nodes,
                # not members of the shared animation skeleton. Recover their
                # offset from the flattened bind transform relative to the
                # equipment's standard SK attachment bone.
                bone_local = ((rig.matrix_world @ bones[target].matrix_local).inverted() @ world)
                attachment_fallbacks.append(f"{original_target}->{target}")
            else:
                bone_local = instance.get("boneLocalMatrix")
            obj.parent = rig
            obj.parent_type = "BONE"
            obj.parent_bone = target
            if bone_local is not None:
                # Blender bone parenting uses the bone tail as its local origin. Clear
                # the automatic keep-transform inverse and offset by one bone length so
                # the source attachment matrix is evaluated from the bone head.
                expected_basis = Matrix.Translation((0, -bones[target].length, 0)) @ Matrix(bone_local)
                obj.matrix_parent_inverse = Matrix.Identity(4)
                obj.matrix_basis = expected_basis
                rigid_bind_checks.append((obj, expected_basis))
            else:
                obj.matrix_world = world
            rigid += 1
    bpy.context.view_layer.update()
    max_rigid_bind_error = max((max(abs(obj.matrix_basis[r][c] - expected[r][c])
                                    for r in range(4) for c in range(4))
                                for obj, expected in rigid_bind_checks), default=0.0)
    if max_rigid_bind_error > 0.001:
        raise ValueError(f"Rigid attachment bind error exceeds tolerance: {max_rigid_bind_error}")
    rig.animation_data.action = action
    bpy.context.scene.frame_set(1)
    root["trs_rig"] = rig.name
    root["trs_skinned_instances"] = skinned
    root["trs_rigid_instances"] = rigid
    root["trs_max_rigid_bind_error"] = max_rigid_bind_error
    root["trs_attachment_fallbacks"] = ", ".join(attachment_fallbacks)
    print(f"TRS_MODEL_ATTACH: {skinned} skinned and {rigid} rigid instances on {rig.name}; "
          f"max rigid bind error {max_rigid_bind_error:.8g}", flush=True)
    if attachment_fallbacks:
        print("TRS_MODEL_ATTACH_FALLBACKS: " + ", ".join(attachment_fallbacks), flush=True)
    if skinned + rigid == 0:
        raise ValueError("Selected model produced no visible mesh to attach")
    return root
