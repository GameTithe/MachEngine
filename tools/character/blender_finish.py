"""Headless Blender 5.3 finishing stage for upright, +Z-facing glTF characters.

Run with --factory-startup --disable-autoexec --python-exit-code 1 -P thisfile
followed by -- and CLI arguments. For trusted, unrigged generated assets only.
"""
import argparse
import sys
import tempfile
from pathlib import Path

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector


def select(obj):
    bpy.ops.object.select_all(action="DESELECT")
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj


def read_mesh(path, label):
    previous = set(bpy.data.objects)
    if path.suffix.lower() == ".glb":
        bpy.ops.import_scene.gltf(filepath=str(path))
    elif path.suffix.lower() == ".obj":
        bpy.ops.wm.obj_import(filepath=str(path))
    else:
        raise ValueError("Expected GLB or OBJ")

    added = set(bpy.data.objects) - previous
    meshes = sorted((o for o in added if o.type == "MESH" and o.data.polygons),
                    key=lambda o: o.name)
    if not meshes or any(o.type == "ARMATURE" for o in added):
        raise ValueError("Expected nonempty unrigged geometry")

    for obj in meshes:
        if obj.data.users > 1:
            obj.data = obj.data.copy()
        world = obj.matrix_world.copy()
        obj.parent = None
        obj.matrix_world = Matrix.Identity(4)
        obj.data.transform(world)
        if world.is_negative:
            obj.data.flip_normals()
    for obj in added.difference(meshes):
        bpy.data.objects.remove(obj, do_unlink=True)

    body = meshes[0]
    select(body)
    if len(meshes) > 1:
        for obj in meshes:
            obj.select_set(True)
        bpy.ops.object.join()
    body.name = label
    body.data.validate()
    body.data.update()
    return body


def positions(mesh):
    xyz = np.empty(3 * len(mesh.vertices), dtype=np.float32)
    mesh.vertices.foreach_get("co", xyz)
    xyz = xyz.reshape(-1, 3)
    if not np.isfinite(xyz).all() or np.ptp(xyz[:, 2]) < 1e-6:
        raise ValueError("Mesh needs a finite nonzero height")
    return xyz


def align(obj, height, floor=0.0, center=(0.0, 0.0)):
    xyz = positions(obj.data)
    lo, hi = xyz.min(axis=0), xyz.max(axis=0)
    mid = (lo + hi) / 2
    scale = height / (hi[2] - lo[2])
    offset = Vector((center[0], center[1], floor)) - Vector((mid[0], mid[1], lo[2])) * float(scale)
    obj.data.transform(Matrix.Translation(offset) @ Matrix.Scale(float(scale), 4))


def neck_height(body):
    # The neck is usually the narrowest section above the torso, including for mascots.
    xyz = positions(body.data)
    slices = []
    for z in np.arange(0.83, 1.53, 0.02):
        section = xyz[np.abs(xyz[:, 2] - z) < 0.022]
        if len(section) >= 6:
            slices.append((np.ptp(section[:, 0]) * np.ptp(section[:, 1]), z))
    return float(min(slices)[1]) if slices else 1.4


def replace_head(body, head, neck):
    # Keep a small neck overlap and separate material slots for each part.
    mesh = bmesh.new()
    try:
        mesh.from_mesh(body.data)
        bmesh.ops.bisect_plane(
            mesh, geom=list(mesh.verts) + list(mesh.edges) + list(mesh.faces),
            plane_co=(0, 0, neck), plane_no=(0, 0, 1), clear_outer=True)
        if not mesh.faces:
            raise ValueError("No torso below neck")
        mesh.to_mesh(body.data)
    finally:
        mesh.free()
    body.data.update()
    xyz = positions(body.data)
    seam = xyz[np.abs(xyz[:, 2] - neck) < 0.003]
    if not len(seam):
        raise ValueError("Neck plane misses mesh")
    align(head, 1.8 - neck + 0.04, neck - 0.04, np.median(seam[:, :2], axis=0))


def reduce_mesh(obj, budget):
    select(obj)
    mesh = obj.data
    before = len(mesh.loop_triangles)
    if before > budget:
        mod = obj.modifiers.new("Game triangle budget", 'DECIMATE')
        mod.ratio = budget / before
        mod.use_collapse_triangulate = True
        bpy.ops.object.modifier_apply(modifier=mod.name)
    if not mesh.polygons:
        raise ValueError("Reduction produced an empty mesh")
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.mesh.delete_loose()
    bpy.ops.mesh.dissolve_degenerate(threshold=1e-7)
    bpy.ops.object.mode_set(mode="OBJECT")
    if not mesh.polygons:
        raise ValueError("No valid faces")
    print(f"{obj.name}: {before} -> {len(mesh.loop_triangles)} triangles")


def humanoid(objects, neck):
    """Initial A-pose weights. Adjust to the character before production animation."""
    bpy.ops.object.armature_add(enter_editmode=True)
    arm = bpy.context.object
    arm.name = "Humanoid"
    bones = arm.data.edit_bones
    bones.remove(bones[0])
    segments = {}

    def bone(name, start, end, parent=None):
        b = bones.new(name)
        b.head, b.tail = start, end
        if parent:
            b.parent = bones[parent]
        segments[name] = (np.array(start), np.array(end))

    hip = neck * 0.58
    shoulder = neck * 0.93
    bone("Hips", (0, 0, hip), (0, 0, hip * 1.13))
    bone("Spine", (0, 0, hip * 1.13), (0, 0, shoulder), "Hips")
    bone("Neck", (0, 0, shoulder), (0, 0, neck), "Spine")
    bone("Head", (0, 0, neck), (0, 0, 1.8), "Neck")
    for suffix, sign in ((".L", 1), (".R", -1)):
        x = 0.12 * sign
        knee = (x * 1.2, -0.03, hip * 0.55)
        ankle = (x * 1.45, 0, 0.10)
        elbow = (x * 3, 0.02, neck * 0.76)
        wrist = (x * 4, -0.02, neck * 0.61)
        bone("Thigh" + suffix, (x, 0, hip), knee, "Hips")
        bone("Shin" + suffix, knee, ankle, "Thigh" + suffix)
        bone("Foot" + suffix, ankle, (x * 1.45, -0.18, 0.05), "Shin" + suffix)
        bone("UpperArm" + suffix, (x * 1.5, 0, shoulder), elbow, "Spine")
        bone("Forearm" + suffix, elbow, wrist, "UpperArm" + suffix)
        bone("Hand" + suffix, wrist, (x * 4.5, -0.04, neck * 0.55), "Forearm" + suffix)
    bpy.ops.object.mode_set(mode="OBJECT")

    for obj in objects:
        obj.vertex_groups.clear()
        obj.parent = arm
        obj.modifiers.new("Skin", "ARMATURE").object = arm
        verts = positions(obj.data)
        if obj != objects[0]:
            obj.vertex_groups.new(name="Head").add(list(range(len(verts))), 1, "REPLACE")
            continue
        # Distance to each finite bone segment, with four normalized influences per vertex.
        dists = []
        for start, end in segments.values():
            axis = end - start
            rel = verts - start
            t = np.clip(rel @ axis / (axis @ axis), 0, 1)
            dists.append(np.sum((rel - t[:, None] * axis)**2, axis=1))
        dist = np.stack(dists, axis=1)
        # Keep the upper face rigid even for stylized, oversized heads.
        face = verts[:, 2] >= neck + 0.04
        dist[face, :] = np.inf
        dist[face, list(segments).index("Head")] = 0.0
        indices = np.argsort(dist, axis=1)[:, :4]
        weights = (np.take_along_axis(dist, indices, axis=1) + 0.002)**-2
        weights /= weights.sum(axis=1, keepdims=True)
        groups = [obj.vertex_groups.new(name=name) for name in segments]
        for i, (ids, amounts) in enumerate(zip(indices, weights)):
            for j, amount in zip(ids, amounts):
                if amount > 0:
                    groups[j].add([i], float(amount), 'REPLACE')


def render_preview(objects, path):
    scene = bpy.context.scene
    scene.render.engine = 'CYCLES'
    scene.cycles.device = 'CPU'
    scene.cycles.samples = 6
    scene.cycles.use_denoising = True
    scene.render.resolution_x = scene.render.resolution_y = 768
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'PNG'
    scene.render.filepath = str(path)
    scene.world = bpy.data.worlds.new("Softbox")
    scene.world.color = (0.42, 0.47, 0.55)
    scene.view_settings.view_transform = "AgX"

    center = Vector((0, 0, 0.9))
    bpy.ops.object.camera_add(location=(1.6, -6.0, 1.55))
    camera = scene.camera = bpy.context.object
    camera.rotation_euler = (center - camera.location).to_track_quat("-Z", "Y").to_euler()
    camera.data.type = "ORTHO"
    bpy.context.view_layer.update()
    local = camera.matrix_world.inverted()
    extent = max(max(abs(x) for x in (local @ Vector(corner))[:2])
                 for obj in objects for corner in obj.bound_box)
    camera.data.ortho_scale = 2.2 * extent
    for pos, watts in [((-2.8, -3, 4), 270), ((3, -2, 2), 110), ((0, 2, 3), 240)]:
        bpy.ops.object.light_add(type="AREA", location=pos)
        light = bpy.context.object
        light.rotation_euler = (center - light.location).to_track_quat("-Z", "Y").to_euler()
        light.data.energy = watts
        light.data.size = 3
    bpy.ops.render.render(write_still=True)


def core_materials():
    # OBJ specular and IOR factors cause Blender to emit extensions rejected by assetcook.
    defaults = {"IOR": 1.5, "Specular IOR Level": 0.5, "Coat Weight": 0.0,
                "Transmission Weight": 0.0, "Sheen Weight": 0.0, "Anisotropic": 0.0}
    for material in bpy.data.materials:
        tree = material.node_tree
        if not tree or not material.users:
            continue
        for shader in tree.nodes:
            if shader.type != "BSDF_PRINCIPLED":
                continue
            for name, value in defaults.items():
                socket = shader.inputs.get(name)
                if socket is not None:
                    for link in list(socket.links):
                        tree.links.remove(link)
                    socket.default_value = value


def core_textures():
    # Pixal3D GLBs can contain EXT_texture_webp. Assetcook accepts core PNG/JPEG.
    with tempfile.TemporaryDirectory() as tmp:
        for index, image in enumerate(list(bpy.data.images)):
            if image.type != 'IMAGE' or not image.users:
                continue
            if not all(image.size):
                raise ValueError("Missing image " + image.name)
            if image.file_format in {'JPEG', 'PNG'}:
                continue
            path = str(Path(tmp) / f"texture_{index}.png")
            image.file_format = 'PNG'
            image.save(filepath=path, save_copy=True)
            converted = bpy.data.images.load(path)
            converted.colorspace_settings.name = image.colorspace_settings.name
            converted.pack()
            image.user_remap(converted)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--preview", type=Path)
    parser.add_argument("--triangles", type=int, default=60000)
    parser.add_argument("--rig", action="store_true")
    parser.add_argument("--head", type=Path)
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
    paths = [p.resolve() for p in (args.input, args.head, args.output, args.preview) if p]
    if len(set(paths)) != len(paths):
        parser.error("Expected distinct input and output paths")
    if args.triangles < 64 or args.output.suffix.lower() != ".glb":
        parser.error("Expected at least 64 triangles and a .glb output")
    if args.preview and args.preview.suffix.lower() != ".png":
        parser.error("Expected a .png preview")

    bpy.ops.wm.read_factory_settings(use_empty=True)
    body = read_mesh(args.input.resolve(), "Body")
    align(body, 1.8)
    neck = neck_height(body) if args.rig or args.head else None
    meshes = [body]
    if args.head:
        head = read_mesh(args.head.resolve(), "Head")
        replace_head(body, head, neck)
        meshes.append(head)
        reduce_mesh(head, args.triangles // 3)
    reduce_mesh(body, args.triangles - sum(len(m.data.loop_triangles) for m in meshes[1:]))
    # Collapse decimation can move the sole below the ground plane.
    floor = float(positions(body.data)[:, 2].min())
    shift = Matrix.Translation((0, 0, -floor))
    for obj in meshes:
        obj.data.transform(shift)
    if args.rig:
        humanoid(meshes, neck - floor)

    core_materials()
    core_textures()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    # Avoid overwriting a previously validated GLB if export or rendering fails.
    with tempfile.TemporaryDirectory(dir=args.output.parent.resolve()) as tmp:
        candidate = Path(tmp) / "candidate.glb"
        result = bpy.ops.export_scene.gltf(
            filepath=str(candidate), export_format="GLB",
            export_animations=False, export_skins=args.rig, export_influence_nb=4,
            export_morph=False, export_image_format="AUTO")
        if "FINISHED" not in result:
            raise RuntimeError("GLB export failed")
        if args.preview:
            args.preview.parent.mkdir(parents=True, exist_ok=True)
            render_preview(meshes, args.preview.resolve())
        candidate.replace(args.output)


if __name__ == "__main__":
    main()
