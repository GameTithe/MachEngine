"""One CPU-only recovery pass for a fragmented static Pixal mesh with embedded PBR textures."""
from pathlib import Path
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "character"))
import blender_finish as finish
from categories import CATEGORIES


def surface(source, span, budget):
    target = source.copy()
    target.data = source.data.copy()
    bpy.context.collection.objects.link(target)
    finish.select(target)
    mesh = target.data
    mesh.remesh_voxel_size = span / 256
    mesh.remesh_voxel_adaptivity = .04
    mesh.use_remesh_fix_poles = False
    mesh.use_remesh_preserve_volume = True
    mesh.use_remesh_preserve_attributes = False
    if "FINISHED" not in bpy.ops.object.voxel_remesh():
        raise ValueError("Cannot reconstruct a continuous surface")
    mod = target.modifiers.new("Smooth voxel staircase", "SMOOTH")
    mod.factor, mod.iterations = .64, 3
    bpy.ops.object.modifier_apply(modifier=mod.name)
    finish.reduce_mesh(target, budget)
    bm = bmesh.new()
    bm.from_mesh(target.data)
    # Decimation can leave isolated triangles that would otherwise waste UV islands.
    single = [f for f in bm.faces if all(e.is_boundary for e in f.edges)]
    if single:
        bmesh.ops.delete(bm, geom=single, context="FACES")
        bm.to_mesh(target.data)
    bm.free()
    bpy.ops.object.shade_smooth_by_angle(angle=1.1)
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.smart_project(angle_limit=1.15, island_margin=.003, area_weight=.6, scale_to_bounds=True)
    bpy.ops.object.mode_set(mode="OBJECT")
    return target


def project_textures(source, target, span):
    """Reproject both maps from the original mesh. Welding after UV splitting corrupts them."""
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = 1
    scene.cycles.max_bounces = 0
    material = bpy.data.materials.new("Surface")
    material.use_nodes = True
    target.data.materials.clear()
    target.data.materials.append(material)
    tree = material.node_tree
    shader = tree.nodes.get("Principled BSDF")
    original = source.data.materials[0].node_tree
    textures = [node for node in original.nodes if node.type == "TEX_IMAGE"]
    if len(textures) != 2 or {node.image.colorspace_settings.name for node in textures} != {"sRGB", "Non-Color"}:
        raise ValueError("Expected Pixal base color and roughness/metallic maps")
    emission = original.nodes.new("ShaderNodeEmission")
    original.links.new(emission.outputs[0], original.nodes.get("Material Output").inputs[0])
    finish.select(target)
    source.select_set(True)
    for texture in textures:
        color = texture.image.colorspace_settings.name == "sRGB"
        original.links.new(texture.outputs[0], emission.inputs[0])
        node = tree.nodes.new("ShaderNodeTexImage")
        image = bpy.data.images.new("Color" if color else "ORM", width=1024, height=1024, alpha=False)
        image.colorspace_settings.name = texture.image.colorspace_settings.name
        node.image = image
        tree.nodes.active = node
        result = bpy.ops.object.bake(type="EMIT", use_selected_to_active=True, cage_extrusion=span*.0048,
                                     max_ray_distance=span*.012, margin=4, margin_type="EXTEND", use_clear=True)
        if "FINISHED" not in result:
            raise RuntimeError("Projection bake failed")
        image.pack()
        if color:
            tree.links.new(node.outputs[0], shader.inputs["Base Color"])
        else:
            split = tree.nodes.new("ShaderNodeSeparateColor")
            tree.links.new(node.outputs[0], split.inputs[0])
            tree.links.new(split.outputs[1], shader.inputs["Roughness"])
            tree.links.new(split.outputs[2], shader.inputs["Metallic"])


def rebuild(folder, category):
    profile = CATEGORIES[category]
    if profile.humanoid:
        raise ValueError("Cannot rebuild a bound character")
    bpy.ops.wm.read_factory_settings(use_empty=True)
    source = finish.read_mesh(folder / "source.glb", category.title())
    extent = np.ptp(finish.positions(source.data), axis=0)
    span = float(max(extent))
    if not .01 <= span <= 100 or min(extent) < span / 64:
        raise ValueError("Too thin for volumetric reconstruction")
    target = surface(source, span, profile.triangles)
    points = finish.positions(target.data)
    low, high = points.min(axis=0), points.max(axis=0)
    if np.max(np.abs((high-low) - extent)) > .05 * span:
        raise ValueError("Reconstruction changed the silhouette")
    project_textures(source, target, span)
    bpy.data.objects.remove(source, do_unlink=True)
    target.name = target.data.name = category.title()
    pivot = (low + high) / 2
    pivot[2] = low[2]
    scale = profile.static_size / float(max(high-low))
    target.data.transform(Matrix.Scale(scale, 4) @ Matrix.Translation(-Vector(pivot)))
    target.data.update()
    finish.core_materials()
    finish.core_textures()
    result = bpy.ops.export_scene.gltf(filepath=str(folder / "rebuilt.glb"), export_format="GLB",
                                       export_animations=False, export_skins=False, export_morph=False)
    if "FINISHED" not in result:
        raise RuntimeError("Reconstructed GLB export failed")


if __name__ == "__main__":
    folder, category = sys.argv[sys.argv.index("--")+1:]
    rebuild(Path(folder), category)
