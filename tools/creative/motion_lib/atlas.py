"""Model Atlas16 in Blender. Head is a separate skinned section for first-person views."""

import math

import bpy
from mathutils import Vector as V


def build(path, palette):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    arm = bpy.data.armatures.new("Atlas16")
    rig = bpy.data.objects.new("Atlas16", arm)
    bpy.context.collection.objects.link(rig)
    bpy.context.view_layer.objects.active = rig
    rig.select_set(True)
    bpy.ops.object.mode_set(mode="EDIT")
    bones = {}

    def bone(name, a, b, parent=None):
        ob = arm.edit_bones.new(name)
        ob.head = a
        ob.tail = b
        if parent:
            ob.parent = arm.edit_bones[parent]
        bones[name] = (V(a), V(b))

    bone("Hips", (0, 0, 0.97), (0, 0, 1.105))
    bone("Spine", (0, 0, 1.105), (0, 0, 1.49), "Hips")
    bone("Neck", (0, 0, 1.49), (0, 0, 1.56), "Spine")
    bone("Head", (0, 0, 1.56), (0, 0, 1.79), "Neck")
    sides = [(".L", 1), (".R", -1)]
    for suf, d in sides:
        bone("UpperArm" + suf, (0.188 * d, 0, 1.437), (0.403 * d, 0, 1.209), "Spine")
        bone("Forearm" + suf, (0.403 * d, 0, 1.209), (0.587 * d, 0, 1.015), "UpperArm" + suf)
        bone("Hand" + suf, (0.587 * d, 0, 1.015), (0.695 * d, 0, 0.894), "Forearm" + suf)
        bone("Thigh" + suf, (0.097 * d, 0, 0.942), (0.106 * d, 0, 0.507), "Hips")
        bone("Shin" + suf, (0.106 * d, 0, 0.507), (0.108 * d, 0, 0.085), "Thigh" + suf)
        bone("Foot" + suf, (0.108 * d, 0, 0.085), (0.108 * d, -0.172, 0.046), "Shin" + suf)
    bpy.ops.object.mode_set(mode="OBJECT")
    points = []
    faces = []
    slots = []
    owners = {}
    colors = [
        ("Carbon", (0.045, 0.078, 0.118)),
        ("Porcelain", (0.79, 0.875, 0.97)),
        ("Jade", (0.045, 0.85, 0.61)),
        ("Saffron", (1.0, 0.42, 0.11)),
        ("Glass", (0.012, 0.025, 0.053)),
        ("Titanium", (0.23, 0.31, 0.42)),
    ]

    # The palette comes from an sRGB picker. Blender stores linear material factors.
    def linear(x):
        return x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4

    for index, key in enumerate(("secondary", "primary", "accent")):
        if key in palette:
            colors[index] = (
                colors[index][0],
                tuple(linear(v / 255) for v in bytes.fromhex(palette[key][1:])),
            )

    def shell(key, slot, rings, origin=(0, 0, 0), axis=(0, 0, 1)):
        base = len(points)
        n = 24
        q = V((0, 0, 1)).rotation_difference(V(axis).normalized())
        for i, (z, xr, yr) in enumerate(rings):
            for j in range(n):
                theta = j * math.tau / n
                local = V((xr * math.cos(theta), yr * math.sin(theta), z))
                points.append(q @ local + V(origin))
                owners.setdefault(key, []).append(len(points) - 1)
                if i:
                    u = base + (i - 1) * n + j
                    v = base + (i - 1) * n + (j + 1) % n
                    faces.append((u, v, v + n, u + n))
                    slots.append(slot)
        faces.extend([list(reversed(range(base, base + n))), list(range(len(points) - n, len(points)))])
        slots.extend([slot, slot])

    def oval(key, slot, o, r):
        shell(
            key,
            slot,
            [
                (math.sin(t) * r[2], math.cos(t) * r[0], math.cos(t) * r[1])
                for t in (-1.54, -1.33, -1.03, -0.7, -0.39, 0, 0.39, 0.7, 1.03, 1.33, 1.54)
            ],
            o,
        )

    def section(key, slot, profile):
        start, tip = bones[key]
        v = tip - start
        shell(key, slot, [(t * v.length, r, r * 0.96) for t, r in profile], start, v)

    oval("Hips", 0, (0, 0, 0.983), (0.172, 0.114, 0.121))
    shell("Hips", 5, [(1.019, 0.156, 0.105), (1.04, 0.164, 0.109), (1.076, 0.15, 0.101)])
    oval("Spine", 0, (0, 0, 1.146), (0.132, 0.094, 0.14))
    shell(
        "Spine",
        1,
        [
            (1.107, 0.089, 0.078),
            (1.14, 0.126, 0.091),
            (1.24, 0.136, 0.098),
            (1.36, 0.181, 0.119),
            (1.425, 0.176, 0.104),
            (1.47, 0.123, 0.08),
            (1.49, 0.078, 0.068),
        ],
    )
    shell("Spine", 5, [(1.163, 0.13, 0.095), (1.177, 0.132, 0.096)])
    oval("Spine", 0, (0, -0.111, 1.381), (0.045, 0.015, 0.045))
    oval("Spine", 2, (0, -0.124, 1.381), (0.025, 0.005, 0.025))
    oval("Neck", 0, (0, 0, 1.525), (0.061, 0.062, 0.094))
    shell(
        "Head",
        1,
        [
            (1.536, 0.047, 0.06),
            (1.581, 0.079, 0.095),
            (1.661, 0.101, 0.108),
            (1.715, 0.095, 0.105),
            (1.752, 0.078, 0.086),
            (1.78, 0.037, 0.045),
            (1.783, 0.006, 0.009),
        ],
    )
    oval("Head", 4, (0, -0.068, 1.655), (0.096, 0.064, 0.068))
    oval("Head", 2, (0, -0.129, 1.657), (0.049, 0.008, 0.009))
    shell("Head", 5, [(1.685, 0.101, 0.11), (1.695, 0.102, 0.111)])
    for d in (-1, 1):
        oval("Head", 0, (0.097 * d, 0, 1.654), (0.015, 0.048, 0.049))
        oval("Head", 2, (0.11 * d, 0, 1.654), (0.006, 0.031, 0.032))
        oval("Hips", 0, (0.127 * d, -0.046, 1.051), (0.031, 0.041, 0.036))
        oval("Hips", 2, (0.127 * d, -0.081, 1.055), (0.015, 0.009, 0.013))
    for sf, d in sides:
        a, b, c, h, k, f = (n + sf for n in ("UpperArm", "Forearm", "Hand", "Thigh", "Shin", "Foot"))
        accent = 2 if d == 1 else 3
        for key, rad in [(a, 0.07), (b, 0.042), (c, 0.034), (h, 0.074), (k, 0.058), (f, 0.044)]:
            oval(key, 0, bones[key][0], (rad,) * 3)
        section(
            a, 1, [(0.04, 0.053), (0.11, 0.073), (0.21, 0.071), (0.48, 0.061), (0.79, 0.046), (0.86, 0.037)]
        )
        section(a, accent, [(0.19, 0.073), (0.28, 0.07)])
        section(b, 1, [(0.08, 0.035), (0.23, 0.055), (0.42, 0.051), (0.79, 0.035), (0.9, 0.033)])
        section(b, accent, [(0.71, 0.041), (0.89, 0.036)])
        section(
            c, 0, [(0, 0.027), (0.23, 0.045), (0.53, 0.045), (0.76, 0.037), (0.95, 0.021), (0.99, 0.009)]
        )
        section(c, accent, [(0.26, 0.046), (0.36, 0.047)])
        section(h, 1, [(0.07, 0.067), (0.18, 0.084), (0.46, 0.077), (0.81, 0.058), (0.89, 0.052)])
        section(h, 5, [(0.76, 0.064), (0.83, 0.059)])
        section(
            k, 1, [(0.08, 0.048), (0.23, 0.066), (0.39, 0.059), (0.61, 0.045), (0.89, 0.036), (0.93, 0.03)]
        )
        section(k, accent, [(0.78, 0.042), (0.88, 0.039)])
        oval(k, 5, bones[k][0] + V((0, -0.041, 0)), (0.057, 0.031, 0.054))
        oval(k, accent, bones[k][0] + V((0, -0.068, 0)), (0.025, 0.009, 0.022))
        shell(
            f,
            0,
            [
                (0, 0.056, 0.118),
                (0.02, 0.059, 0.125),
                (0.052, 0.058, 0.13),
                (0.069, 0.05, 0.105),
                (0.074, 0.042, 0.08),
            ],
            (0.108 * d, -0.062, 0),
        )
        shell(
            f,
            1,
            [(0.022, 0.060, 0.128), (0.048, 0.061, 0.133), (0.068, 0.056, 0.104), (0.082, 0.046, 0.068)],
            (0.108 * d, -0.061, 0),
        )
        oval(f, accent, (0.108 * d, -0.147, 0.044), (0.054, 0.056, 0.031))
    materials = []
    for label, rgb in colors:
        mat = bpy.data.materials.new(label)
        mat.diffuse_color = (*rgb, 1)
        mat.use_nodes = True
        shader = mat.node_tree.nodes.get("Principled BSDF")
        shader.inputs["Base Color"].default_value = (*rgb, 1)
        shader.inputs["Metallic"].default_value = 0.58 if label == "Titanium" else 0.08
        shader.inputs["Roughness"].default_value = 0.28 if label in ("Glass", "Titanium") else 0.43
        materials.append(mat)

    # Keep the original material slots so both sections share their palette.
    for section_name, head_only in (("Atlas body", False), ("Head", True)):
        remap = {
            i: j
            for j, i in enumerate(
                idx for name, v in owners.items() if (name == "Head") == head_only for idx in v
            )
        }
        selected = [([remap[i] for i in face], m) for face, m in zip(faces, slots) if face[0] in remap]
        mesh = bpy.data.meshes.new(section_name)
        mesh.from_pydata([points[i] for i in remap], [], [f for f, _ in selected])
        mesh.update()
        body = bpy.data.objects.new(section_name, mesh)
        bpy.context.collection.objects.link(body)
        for mat in materials:
            body.data.materials.append(mat)
        for p, (_, m) in zip(mesh.polygons, selected):
            p.material_index = m
            p.use_smooth = len(p.vertices) == 4
        for name, indices in owners.items():
            if indices[0] in remap:
                body.vertex_groups.new(name=name).add([remap[i] for i in indices], 1, "REPLACE")
        body.modifiers.new("Skeleton", "ARMATURE").object = rig
        body.parent = rig
    bpy.ops.export_scene.gltf(
        filepath=str(path), export_format="GLB", export_skins=True, export_animations=False
    )
