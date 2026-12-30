"""Repair a rejected Pixal high character using the unbound full-body reference."""
from collections import Counter
import json
from pathlib import Path
import sys
from types import SimpleNamespace

import bmesh
import bpy
import numpy as np
from mathutils import Matrix

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "character"))
import assembly
import blender_finish as finish


def _trim_head(head):
    # A neck cut occasionally retains two tiny shoulder tips. Count connected
    # triangles across UV seams, but keep all UVs and vertex normals intact.
    mesh = head.data
    xyz = assembly.vertices(head)
    faces = np.empty(len(mesh.loop_triangles) * 3, dtype=np.int32)
    mesh.loop_triangles.foreach_get("vertices", faces)
    _, ids = np.unique(np.round(xyz.astype(float), 7), axis=0, return_inverse=True)
    ids = ids.reshape(-1)
    parent = list(range(int(ids.max()) + 1))

    def component(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    triangles = ids[faces].reshape(-1, 3)
    for a, b, c in triangles.tolist():
        parent[component(b)] = parent[component(c)] = component(a)
    groups = Counter(component(i) for i in triangles[:, 0].tolist())
    main, count = groups.most_common(1)[0]
    if count < len(triangles) * .99:
        raise ValueError("Too many disconnected surfaces in the reference head")
    removed = len(triangles) - count
    if removed:
        bm = bmesh.new()
        try:
            bm.from_mesh(mesh)
            scraps = [v for v in bm.verts if component(ids[v.index]) != main]
            bmesh.ops.delete(bm, geom=scraps, context="VERTS")
            bm.to_mesh(mesh)
        finally:
            bm.free()
    for face in mesh.polygons:
        face.use_smooth = True
    mesh.update()
    return removed


def _crop(obj, height, upper):
    # Only cross the gap between the torso and the arms. Refuse ambiguous poses.
    xyz = assembly.vertices(obj)
    band = np.abs(xyz[np.abs(xyz[:, 2] - height) < .035, 0])
    if not len(band) or not np.any(band < .2) or np.any((band > .255) & (band < .305)):
        raise ValueError("Cannot isolate the hands from the pelvis")
    mesh = bmesh.new()
    try:
        mesh.from_mesh(obj.data)
        bmesh.ops.bisect_plane(mesh, geom=list(mesh.verts) + list(mesh.edges) + list(mesh.faces),
                               plane_co=(0, 0, height), plane_no=(0, 0, 1), clear_outer=not upper)
        if upper:
            removed = [v for v in mesh.verts if v.co.z < height - 1e-6 and abs(v.co.x) < .28]
        else:
            removed = [v for v in mesh.verts if abs(v.co.x) > .28]
        bmesh.ops.delete(mesh, geom=removed, context="VERTS")
        mesh.to_mesh(obj.data)
    finally:
        mesh.free()
    obj.data.update()


def recover(folder):
    settings = json.loads((folder / "parts.json").read_bytes())
    bpy.ops.wm.read_factory_settings(use_empty=True)
    body = finish.read_mesh(folder / "body.glb", "Body")
    finish.align(body, 1.8)
    neck, waist = [cut * 1.8 for cut in settings["cuts"]]
    legs = assembly.copy_mesh(body, "Lower reference") if "Lower" in settings["parts"] else None
    args = SimpleNamespace(head=None, upper=folder / "upper.glb", lower=None, hands=None, hair=None)
    parts, joints = assembly.assemble(body, args, neck, waist, finish.read_mesh)
    info = {"replaced": settings["parts"]}
    if legs is not None:
        # A cut just below the fingertips splits the two thighs. Preserve the
        # original arm silhouettes, but move the central cut above the crotch.
        bpy.data.objects.remove(parts["Lower"], do_unlink=True)
        parts["Lower"] = legs
        height = max(waist, min(1.08, max(.98, neck * .664)))
        _crop(parts["Lower"], height + .022, False)
        _crop(parts["Upper"], height - .023, True)
        info["pelvis_m"] = height
    assembly.finish(parts, joints, 60000, finish.reduce_mesh)
    if "Head" in settings["parts"]:
        info["shoulder_triangles_removed"] = _trim_head(parts["Head"])
    meshes = list(parts.values())
    floor = min(float(assembly.vertices(obj)[:, 2].min()) for obj in meshes)
    for key, obj in parts.items():
        obj.data.transform(Matrix.Translation((0, 0, -floor)))
        obj.rename(key, mode="ALWAYS")
        obj.data.rename(key, mode="ALWAYS")
        obj.data.update()
    # The visual seam is independent of the original skeleton's hip position.
    finish.humanoid(meshes, neck + settings["shift"], waist + settings["shift"])
    finish.core_materials()
    finish.core_textures()
    result = bpy.ops.export_scene.gltf(filepath=str(folder / "parts.glb"), export_format="GLB",
                                       export_animations=False, export_skins=True, export_influence_nb=4,
                                       export_morph=False)
    if "FINISHED" not in result:
        raise RuntimeError("Character repair export failed")
    (folder / "fit.json").write_text(json.dumps(info, indent=2), encoding="utf-8")


if __name__ == "__main__":
    recover(Path(sys.argv[sys.argv.index("--") + 1]))
