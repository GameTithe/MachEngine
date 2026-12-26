"""CPU-only topology audit, reversible candidate repair and six orthographic views.

Run in a fresh Blender background process on a preflighted embedded GLB.
"""
import argparse
import json
from pathlib import Path
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector
from mathutils.bvhtree import BVHTree


def components(faces, coords=None):
    """Count triangle groups sharing vertices, including minute disconnected islands."""
    parents = list(range(int(faces.max()) + 1))

    def root(i):
        while parents[i] != i:
            parents[i] = parents[parents[i]]
            i = parents[i]
        return i

    for a, b, c in faces.tolist():
        a = root(a)
        parents[root(b)] = parents[root(c)] = a
    labels = [root(i) for i in faces[:, 0].tolist()]
    _, regions, sizes = np.unique(labels, return_inverse=True, return_counts=True)
    detached = 0
    if coords is not None and 1 < len(sizes) <= 2048:
        # UV seams split neighboring faces. Flag islands only if their expanded
        # bounds do not touch *any* other region, keeping nearby seams intact.
        low = np.full((len(sizes), 3), np.inf)
        high = np.full((len(sizes), 3), -np.inf)
        np.minimum.at(low, regions, coords.min(axis=1))
        np.maximum.at(high, regions, coords.max(axis=1))
        margin = np.ptp(coords.reshape(-1, 3), axis=0).max() * 0.01
        for lo, hi in zip(low, high):
            touching = ((high + margin >= lo) & (low - margin <= hi)).all(axis=1)
            if np.count_nonzero(touching) == 1:
                detached += 1
    return sorted(sizes.tolist(), reverse=True), detached


def positions(obj):
    points = np.empty(len(obj.data.vertices) * 3, dtype=np.float32)
    obj.data.vertices.foreach_get("co", points)
    matrix = np.asarray(obj.matrix_world)
    world = points.reshape(-1, 3) @ matrix[:3, :3].T + matrix[:3, 3]
    if not len(world) or not np.isfinite(world).all() or np.abs(world).max() > 1e5:
        raise ValueError("Invalid vertex position or world transform")
    return world


def topology(obj, world):
    mesh = obj.data
    loops = np.empty(len(mesh.loops), dtype=np.int32)
    mesh.loops.foreach_get("vertex_index", loops)
    if len(loops) != 3 * len(mesh.polygons) or not len(loops):
        raise ValueError("Expected nonempty triangles")
    indices = loops.reshape(-1, 3)
    # glTF splits vertices at UV and normal seams. Weld only an analysis copy.
    _, welded = np.unique(np.round(world, 7), axis=0, return_inverse=True)
    faces = welded.reshape(-1)[indices]
    groups, detached = components(faces, world[indices])
    edges = np.concatenate((faces[:, [0, 1]], faces[:, [1, 2]], faces[:, [2, 0]]))
    _, edge_index, counts = np.unique(np.sort(edges, axis=1), axis=0,
                                      return_inverse=True, return_counts=True)
    balance = np.bincount(edge_index.reshape(-1), weights=np.sign(edges[:, 1] - edges[:, 0]))
    a, b, c = (world[indices[:, i]] for i in range(3))
    cross = np.cross(b - a, c - a)
    area = np.linalg.norm(cross, axis=1) / 2
    volume = float((a * cross).sum() / 6)
    stats = {
        "triangles": len(indices), "edges": len(counts), "area": float(area.sum()),
        "loose": len(world) - len(np.unique(loops)), "degenerate": int((area < 1e-14).sum()),
        "boundary_edges": int((counts == 1).sum()), "multi_edges": int((counts > 2).sum()),
        "inconsistent_edges": int(((counts == 2) & (balance != 0)).sum()),
        "inverted": bool(volume < -1e-12 and np.all(counts == 2)),
        "components": len(groups), "detached": detached, "largest_component": groups[0],
        "debris_faces": sum(size for size in groups[1:] if size <= max(8, len(faces) // 1000)),
    }
    layer = mesh.uv_layers.active
    if layer:
        data = np.empty(len(loops) * 2, dtype=np.float32)
        layer.uv.foreach_get("vector", data)
        uv = data.reshape(-1, 2)
        uv_faces = uv.reshape(-1, 3, 2)
        delta = uv_faces[:, 1:] - uv_faces[:, :1]
        determinant = delta[:, 0, 0] * delta[:, 1, 1] - delta[:, 0, 1] * delta[:, 1, 0]
        _, uv_index = np.unique(np.column_stack((faces.ravel(), uv)), axis=0, return_inverse=True)
        stats.update(uv_islands=len(components(uv_index.reshape(-1, 3))[0]),
                     collapsed_uv=int((np.abs(determinant) < 1e-12).sum()),
                     outside_uv=int(((uv < -0.002) | (uv > 1.002)).any(axis=1).sum()))
    return stats, indices


def analyze(objects):
    geometry, trees, seams = {}, {}, {}
    lower, upper = bounds(objects)
    for obj in objects:
        world = positions(obj)
        stats, indices = topology(obj, world)
        geometry[obj.name] = stats
        if len(objects) > 1:
            trees[obj.name] = BVHTree.FromPolygons(world.tolist(), indices.tolist(),
                                                  all_triangles=True, epsilon=1e-5)
    torso = "Upper" if "Upper" in trees else "Body"
    links = [(torso, part) for part in ("Lower", "Head", "Hand.L", "Hand.R")]
    links.append(("Head" if "Head" in trees else torso, "Hair"))
    for a, b in links:
        if a in trees and b in trees:
            seams[a + "/" + b] = len(trees[a].overlap(trees[b]))
    return {"meshes": geometry, "seams": seams, "dimensions": (upper - lower).tolist(),
            "pivot": [float((lower[i] + upper[i]) / 2) for i in (0, 1)] + [float(lower[2])]}


def bounds(objects):
    points = np.vstack([positions(obj) for obj in objects])
    return points.min(axis=0), points.max(axis=0)


def clean_mesh(obj, stats):
    repairs = []
    bm = bmesh.new()
    try:
        bm.from_mesh(obj.data)
        faces = [f for f in bm.faces if f.calc_area() < 1e-14]
        if faces:
            bmesh.ops.delete(bm, geom=faces, context="FACES_ONLY")
            repairs.append("degenerate_faces")
        loose = [v for v in bm.verts if not v.link_faces]
        if loose:
            bmesh.ops.delete(bm, geom=loose, context="VERTS")
            repairs.append("loose_vertices")
        if not bm.faces:
            raise ValueError("No faces remaining")
        if stats["inverted"] and not stats["inconsistent_edges"]:
            bmesh.ops.reverse_faces(bm, faces=list(bm.faces))
            repairs.append("inverted_winding")
        elif stats["inconsistent_edges"] and all(e.is_manifold for e in bm.edges):
            bmesh.ops.recalc_face_normals(bm, faces=list(bm.faces))
            repairs.append("winding")
        if repairs:
            bm.normal_update()
            bm.to_mesh(obj.data)
            obj.data.update()
    finally:
        bm.free()
    return repairs


def repair(objects, audit, args):
    """Only touch defects that can be corrected without inferring missing surfaces."""
    repairs = []
    normals = json.loads((args.out / "normals.json").read_text(encoding="utf8")) if args.normals else []
    for obj in objects:
        stats = audit["meshes"][obj.name]
        fixes = []
        if any(stats[k] for k in ("loose", "degenerate", "inverted", "inconsistent_edges")):
            fixes = clean_mesh(obj, stats)
            repairs.extend(f"{obj.name}:{fix}" for fix in fixes)
        if (obj.name in normals or any("winding" in fix for fix in fixes)) and obj.data.has_custom_normals:
            bpy.ops.object.select_all(action="DESELECT")
            obj.select_set(True)
            bpy.context.view_layer.objects.active = obj
            bpy.ops.mesh.customdata_custom_splitnormals_clear()
            repairs.append(obj.name + ":normals")
    if args.loose:
        repairs.append("unused_indices")
    # Preserve all skinned topology and bone transforms when adjusting size/budget.
    if args.size and len(objects) == 1 and not bpy.data.armatures:
        obj = objects[0]
        original = len(obj.data.polygons)
        if args.budget < original <= 1.25 * args.budget:
            bpy.context.view_layer.objects.active = obj
            mod = obj.modifiers.new("Budget", "DECIMATE")
            mod.ratio = args.budget / original
            mod.use_collapse_triangulate = True
            bpy.ops.object.modifier_apply(modifier=mod.name)
            repairs.append("triangle_budget")
        low, high = bounds(objects)
        pivot = (high + low) / 2
        pivot[2] = low[2]
        extent = float(max(high - low))
        if extent > 1e-6 and (abs(extent - args.size) > args.size * 0.02
                             or np.max(np.abs(pivot)) > args.size * 0.025):
            obj.matrix_world = Matrix.Scale(args.size / extent, 4) @ Matrix.Translation(-Vector(pivot)) @ obj.matrix_world
            bpy.context.view_layer.objects.active = obj
            bpy.ops.object.select_all(action="DESELECT")
            obj.select_set(True)
            bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
            repairs.append("scale_and_pivot")
    return repairs


def render(objects, directory):
    low, high = bounds(objects)
    center = Vector((low + high) / 2)
    span = float(max(high - low))
    if not 0.0001 <= span <= 10000:
        raise ValueError("Invalid render size")
    scene = bpy.context.scene
    for obj in list(scene.objects):
        if obj.type in ("LIGHT", "CAMERA"):
            bpy.data.objects.remove(obj, do_unlink=True)
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = 3
    scene.cycles.use_denoising = True
    scene.render.resolution_x = scene.render.resolution_y = 384
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "PNG"
    scene.world = bpy.data.worlds.new("Neutral")
    scene.world.color = (0.75, 0.75, 0.75)
    for offset in ((2, -3, 4), (-2, 3, 2), (0, -1, -3)):
        bpy.ops.object.light_add(type="AREA", location=center + Vector(offset) * span)
        light = bpy.context.object
        light.rotation_euler = (center - light.location).to_track_quat("-Z", "Y").to_euler()
        light.data.energy = 110 * span**2
        light.data.size = 2 * span
    bpy.ops.object.camera_add()
    camera = scene.camera = bpy.context.object
    camera.data.type = "ORTHO"
    camera.data.clip_start, camera.data.clip_end = span / 100, span * 10
    for name, direction in [("front", (0, -1, 0)), ("left", (1, 0, 0)), ("back", (0, 1, 0)),
                            ("right", (-1, 0, 0)), ("top", (0, 0, 1)), ("bottom", (0, 0, -1))]:
        camera.location = center + Vector(direction) * (3 * span)
        camera.rotation_euler = (-Vector(direction)).to_track_quat("-Z", "Y").to_euler()
        camera.data.ortho_scale = 1.12 * max(span / 5, max((high - low)[i] for i in range(3) if not direction[i]))
        scene.render.filepath = str(directory / (name + ".png"))
        bpy.ops.render.render(write_still=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--render", action="store_true")
    parser.add_argument("--repair", action="store_true")
    parser.add_argument("--loose", action="store_true")
    parser.add_argument("--normals", action="store_true")
    parser.add_argument("--budget", type=int)
    parser.add_argument("--size", type=float)
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
    bpy.ops.wm.read_factory_settings(use_empty=True)
    result = bpy.ops.import_scene.gltf(filepath=str(args.input), merge_vertices=True,
                                     disable_bone_shape=True, bone_heuristic="BLENDER")
    objects = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    if "FINISHED" not in result or not objects:
        raise ValueError("No imported meshes")
    if args.render:
        render(objects, args.out)
        return
    data = analyze(objects)
    if args.repair:
        try:
            data["repairs"] = repair(objects, data, args)
            if data["repairs"]:
                exported = bpy.ops.export_scene.gltf(
                    filepath=str(args.out / "candidate.glb"), export_format="GLB",
                    export_animations=False, export_skins=True, export_influence_nb=4,
                    export_morph=False, export_image_format="AUTO")
                if "FINISHED" not in exported:
                    data["repairs"] = []
        except (RuntimeError, ValueError, AttributeError):
            data["repair_failed"] = True
            data["repairs"] = []
    (args.out / "analysis.json").write_text(json.dumps(data, allow_nan=False), encoding="utf8")


if __name__ == "__main__":
    main()
