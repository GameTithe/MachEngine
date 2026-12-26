"""Headless Blender 5.3 finishing stage for glTF characters and static models.

Run with --factory-startup --disable-autoexec --python-exit-code 1 -P thisfile
followed by -- and CLI arguments. For trusted, unrigged generated assets only.
"""
import argparse
import sys
import tempfile
from pathlib import Path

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


def positions(mesh, *, require_height=True):
    xyz = np.empty(3 * len(mesh.vertices), dtype=np.float32)
    mesh.vertices.foreach_get("co", xyz)
    xyz = xyz.reshape(-1, 3)
    if not len(xyz) or not np.isfinite(xyz).all():
        raise ValueError("Expected finite mesh positions")
    if require_height and np.ptp(xyz[:, 2]) < 1e-6:
        raise ValueError("Mesh needs a nonzero height")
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
    mesh.validate()
    mesh.update()
    if not mesh.polygons:
        raise ValueError("No valid faces")
    print(f"{obj.name}: {before} -> {len(mesh.loop_triangles)} triangles")


def humanoid(objects, neck, waist=None):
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

    hip = waist if waist is not None else neck * 0.58
    shoulder = max(neck * 0.93, hip + (neck - hip)*0.65)
    spine = min(hip * 1.13, (hip + shoulder)*0.5)
    bone("Hips", (0, 0, hip), (0, 0, spine))
    bone("Spine", (0, 0, spine), (0, 0, shoulder), "Hips")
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
        if obj.get("maha_part") in ("Head", "Hair"):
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
        # Follow the rigid head at the inside edge of the collar while keeping
        # outer shoulder vertices on the arm rig.
        if obj.get("maha_part") in ("Upper", "Body"):
            blend = np.clip((verts[:, 2] - neck + 0.045) / 0.085, 0, 1)
            blend *= np.clip((0.23 - np.abs(verts[:, 0])) / 0.10, 0, 1)
            head_index = list(segments).index("Head")
            rows = np.flatnonzero(blend > 0)
            t = blend[rows]
            t = t*t*(3-2*t)
            # Reuse the head slot or replace the least influential bone.
            matches = indices[rows] == head_index
            slot = np.where(matches.any(axis=1), matches.argmax(axis=1), 3)
            new = ~matches.any(axis=1)
            indices[rows, slot] = head_index
            weights[rows[new], 3] = 0
            weights[rows] *= ((1-t)/weights[rows].sum(axis=1))[:, None]
            weights[rows, slot] += t
        groups = [obj.vertex_groups.new(name=name) for name in segments]
        for i, (ids, amounts) in enumerate(zip(indices, weights)):
            for j, amount in zip(ids, amounts):
                if amount > 0:
                    groups[j].add([i], float(amount), 'REPLACE')


def render_preview(objects, path, static_size):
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

    bpy.context.view_layer.update()
    scale = static_size / 1.8 if static_size else 1.0
    center = Vector((0, 0, objects[0].dimensions.z / 2 if static_size else 0.9))
    direction = Vector((2.6, -6.0, 2.6) if static_size else (1.6, -6.0, 0.65))
    bpy.ops.object.camera_add(location=center + direction * scale)
    camera = scene.camera = bpy.context.object
    camera.data.clip_start = 0.1 * scale
    camera.data.clip_end = 100 * scale
    camera.rotation_euler = (center - camera.location).to_track_quat("-Z", "Y").to_euler()
    camera.data.type = "ORTHO"
    bpy.context.view_layer.update()
    local = camera.matrix_world.inverted()
    extent = max(max(abs(x) for x in (local @ Vector(corner))[:2])
                 for obj in objects for corner in obj.bound_box)
    camera.data.ortho_scale = 2.2 * extent
    for pos, watts in [((-2.8, -3, 4), 270), ((3, -2, 2), 110), ((0, 2, 3), 240)]:
        offset = Vector(pos) - Vector((0, 0, 0.9))
        bpy.ops.object.light_add(type="AREA", location=center + offset * scale)
        light = bpy.context.object
        light.rotation_euler = (center - light.location).to_track_quat("-Z", "Y").to_euler()
        light.data.energy = watts * scale**2
        light.data.size = 3 * scale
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


def static_object(args):
    obj = read_mesh(args.input.resolve(), args.static_name)
    reduce_mesh(obj, args.triangles)
    # Use the final geometry for the pivot, since decimation can move its extrema.
    xyz = positions(obj.data, require_height=False)
    low, high = xyz.min(axis=0), xyz.max(axis=0)
    span = float(max(high - low))
    if span < 1e-6:
        raise ValueError("Static model has no extent")
    pivot = (high + low) / 2
    pivot[2] = low[2]
    obj.data.transform(Matrix.Scale(args.static_size / span, 4) @ Matrix.Translation(-Vector(pivot)))
    obj.data.update()
    obj.rename(args.static_name, mode="ALWAYS")
    obj.data.rename(args.static_name, mode="ALWAYS")
    return obj


def character_meshes(args, pieces):
    body = read_mesh(args.input.resolve(), "Body")
    align(body, 1.8)
    neck = args.cuts[0]*1.8 if args.cuts else neck_height(body)
    waist = args.cuts[1]*1.8 if args.cuts else neck * 0.50
    if any(pieces):
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import assembly
        parts, joints = assembly.assemble(body, args, neck, waist, read_mesh)
        assembly.finish(parts, joints, args.triangles, reduce_mesh)
        meshes = list(parts.values())
    else:
        meshes = [body]
        reduce_mesh(body, args.triangles)
    floor = min(float(positions(obj.data)[:, 2].min()) for obj in meshes)
    shift = Matrix.Translation((0, 0, -floor))
    for obj in meshes:
        obj.data.transform(shift)
        label = obj.get("maha_part", "Body")
        if label == "Head":
            # Avoid faceted lighting across cheeks after decimation.
            obj.data.polygons.foreach_set("use_smooth", np.ones(len(obj.data.polygons), dtype=bool))
            obj.data.update()
        obj.rename(label, mode="ALWAYS")
        obj.data.rename(label, mode="ALWAYS")
    if args.rig:
        humanoid(meshes, neck - floor, waist-floor if args.cuts else None)
    return meshes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--preview", type=Path)
    parser.add_argument("--triangles", type=int, default=60000)
    parser.add_argument("--rig", action="store_true")
    parser.add_argument("--static-name", choices=("Creature", "Weapon", "Prop", "Environment", "Vehicle"))
    parser.add_argument("--static-size", type=float, help="Longest dimension in meters")
    for key in ("head", "upper", "lower", "hands", "hair"):
        parser.add_argument("--" + key, type=Path)
    parser.add_argument("--cuts", nargs=2, type=float, metavar=("NECK", "WAIST"))
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
    pieces = (args.head, args.upper, args.lower, args.hands, args.hair)
    if args.static_name is not None or args.static_size is not None:
        if not args.static_name or args.static_size is None or not 0 < args.static_size < float("inf"):
            parser.error("Static models require a name and finite positive size")
        if args.rig or args.cuts or any(pieces):
            parser.error("Static models cannot use a humanoid rig, cuts or parts")
    paths = [p.resolve() for p in (args.input, *pieces, args.output, args.preview) if p]
    if args.cuts:
        n, w = args.cuts
        if not (0.1 <= w <= n - 0.08 and n <= 0.94):
            parser.error("Expected neck and waist as height fractions from the floor")
    if len(set(paths)) != len(paths):
        parser.error("Expected distinct input and output paths")
    if args.triangles < 64 or args.output.suffix.lower() != ".glb":
        parser.error("Expected at least 64 triangles and a .glb output")
    if args.preview and args.preview.suffix.lower() != ".png":
        parser.error("Expected a .png preview")

    bpy.ops.wm.read_factory_settings(use_empty=True)
    meshes = [static_object(args)] if args.static_name else character_meshes(args, pieces)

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
            render_preview(meshes, args.preview.resolve(), args.static_size)
        candidate.replace(args.output)


if __name__ == "__main__":
    main()
