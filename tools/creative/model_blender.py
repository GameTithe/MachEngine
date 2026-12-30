"""Headless Blender entry point for the trusted, validated MachStudio model recipe."""
import json
from pathlib import Path
import sys

import bpy
import numpy as np
from mathutils import Matrix, Vector

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "character"))
import blender_finish
import model
import model_geometry as geometry
import model_kit


def _bounds(objects):
    return np.concatenate([blender_finish.positions(obj.data, require_height=False) for obj in objects])


def _weapon_anchor(obj):
    # The four-view contract requests a vertical weapon, grip down. Measure a
    # section through its lower handle rather than centering on an offset axe head.
    vertices = _bounds([obj])
    low, high = vertices.min(axis=0), vertices.max(axis=0)
    h = float(high[2] - low[2])
    if h < max(high - low) * .67:
        raise ValueError("Expected an upright weapon")
    z = low[2] + h * .113
    edges = np.empty(len(obj.data.edges) * 2, dtype=np.int32)
    obj.data.edges.foreach_get("vertices", edges)
    a, b = vertices[edges.reshape(-1, 2)].transpose(1, 0, 2)
    crossing = (a[:, 2] < z) != (b[:, 2] < z)
    if not np.any(crossing):
        raise ValueError("No grip cross section")
    a, b = a[crossing], b[crossing]
    points = a + (b-a) * (z-a[:, 2:3]) / (b[:, 2:3]-a[:, 2:3])
    return (points.min(axis=0) + points.max(axis=0))/2


def _batch(objects, name):
    # Keep separate editable parts in the .blend. The game version uses at most
    # three material draws and per-corner linear colors instead of a texture atlas.
    bpy.ops.object.select_all(action="DESELECT")
    for obj in objects:
        obj.select_set(True)
    bpy.context.view_layer.objects.active = body = objects[0]
    if len(objects) > 1:
        bpy.ops.object.join()
    body.data.transform(body.matrix_world)
    body.matrix_world = Matrix.Identity(4)
    mesh = body.data
    body.name = mesh.name = name
    slots = list(mesh.materials)
    layer = mesh.color_attributes.new(name="Palette", type="FLOAT_COLOR", domain="CORNER")
    groups = list(dict.fromkeys(m["surface"] for m in slots))
    indices = []
    for face in mesh.polygons:
        mat = slots[face.material_index]
        for i in face.loop_indices:
            layer.data[i].color = mat.diffuse_color
        indices.append(groups.index(mat["surface"]))
    mesh.materials.clear()
    for key in groups:
        mat = geometry.material(key, (1, 1, 1), key)
        tree = mat.node_tree
        node = tree.nodes.new("ShaderNodeVertexColor")
        node.layer_name = layer.name
        tree.links.new(node.outputs["Color"], tree.nodes.get("Principled BSDF").inputs["Base Color"])
        mesh.materials.append(mat)
    for face, index in zip(mesh.polygons, indices, strict=True):
        face.material_index = index
    mesh.update()
    return body


def _save_editable(objects, path, direct):
    bpy.context.scene.unit_settings.system = "METRIC"
    vertices = _bounds(objects)
    low, high = vertices.min(axis=0), vertices.max(axis=0)
    if direct:
        # The editable source keeps movable individual pieces. The exported
        # game mesh is joined in world space and retains the intended origin.
        for obj in objects:
            obj.select_set(True)
        bpy.context.view_layer.objects.active = objects[0]
        bpy.ops.object.origin_set(type="ORIGIN_GEOMETRY", center="BOUNDS")
        bpy.ops.object.select_all(action="DESELECT")
    for screen in bpy.data.screens:
        for area in screen.areas:
            if area.type != "VIEW_3D":
                continue
            view = area.spaces.active
            view.shading.color_type = "MATERIAL" if direct else "TEXTURE"
            view.region_3d.view_location = Vector((low+high)/2)
            view.region_3d.view_distance = float(max(high-low)) * 1.65
            view.region_3d.view_rotation = Vector((-.35, 1, -.21)).to_track_quat("-Z", "Y")
    bpy.ops.wm.save_as_mainfile(filepath=str(path), compress=True)


def main(directory):
    spec = model.validate(json.loads((directory / "recipe.json").read_text(encoding="utf-8")))
    bpy.ops.wm.read_factory_settings(use_empty=True)
    direct = spec["method"] != "pixal"
    weapon = spec["category"] == "weapon"
    if spec["method"] == "kit":
        shop = geometry.Workshop(spec)
        model_kit.assemble(shop, spec["parts"])
        objects = shop.parts
    elif direct:
        shop = geometry.Workshop(spec)
        getattr(shop, spec["shape"])()
        objects = shop.parts
        # Vary proportions as well as ornamentation. Keep the default silhouette
        # and the authored origin, then normalize the longest dimension below.
        index = spec["seed"] - 42
        width = 1 + (((index + 4) % 9) - 4) * .025
        depth = 1 + (((index + 2) % 5) - 2) * .03
        for obj in objects:
            obj.data.transform(Matrix.Diagonal((width, depth, 1, 1)))
    else:
        objects = [blender_finish.read_mesh(directory / "reviewed.glb", spec["category"].title())]
        blender_finish.core_materials()
        blender_finish.core_textures()
    vertices = _bounds(objects)
    low, high = vertices.min(axis=0), vertices.max(axis=0)
    if min(high-low) <= 1e-6:
        raise ValueError("Model has no volume")
    if weapon:
        pivot = np.zeros(3) if direct else _weapon_anchor(objects[0])
    else:
        pivot = (low+high)/2
        pivot[2] = low[2]
    scale = float(spec["size"] / max(high-low))
    placement = Matrix.Scale(scale, 4) @ Matrix.Translation(-Vector(pivot))
    for obj in objects:
        obj.data.transform(placement)
        obj.data.update()
    bpy.context.view_layer.update()
    stats = dict(parts=len(objects), dimensions=[round(float(x*scale), 6) for x in high-low],
                 origin="grip" if weapon else "base",
                 pivot_before_alignment=[round(float(x), 6) for x in pivot])
    (directory / "geometry.json").write_text(json.dumps(stats, indent=2), encoding="utf-8")
    _save_editable(objects, directory / "model.blend", direct)
    if direct:
        _batch(objects, (spec.get("shape") or spec["category"]).title())
    result = bpy.ops.export_scene.gltf(
        filepath=str(directory / "candidate.glb"), export_format="GLB",
        export_animations=False, export_skins=False, export_morph=False,
        export_vertex_color="ACTIVE" if direct else "MATERIAL")
    if "FINISHED" not in result:
        raise RuntimeError("Failed to export the model")


if __name__ == "__main__":
    main(Path(sys.argv[sys.argv.index("--")+1]))
