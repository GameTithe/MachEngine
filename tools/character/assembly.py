"""Fit separate A-pose surfaces to the world-space reference in Blender metres."""

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector
from mathutils.bvhtree import BVHTree


def vertices(obj):
    value = np.empty(len(obj.data.vertices)*3, dtype=np.float32)
    obj.data.vertices.foreach_get("co", value)
    value = value.reshape(-1, 3)
    if not len(value) or not np.isfinite(value).all():
        raise ValueError(f"Invalid coordinates for {obj.name}")
    return value


def fit(obj, bounds):
    xyz = vertices(obj)
    span = np.ptp(xyz, axis=0)
    lo, hi = bounds
    if np.any(span < 1e-5) or np.any(hi-lo < 1e-5):
        raise ValueError(f"Flat or empty part {obj.name}")
    factors = (hi-lo)/span
    transform = Matrix.Diagonal((*factors, 1.0))
    transform.translation = Vector(lo - xyz.min(axis=0)*factors)
    obj.data.transform(transform)
    obj.data.update()


def trim(obj, center, normal, sleeve=None):
    """Cut only reference geometry. BMesh interpolates UVs on the new edges."""
    mesh = bmesh.new()
    try:
        mesh.from_mesh(obj.data)
        bmesh.ops.bisect_plane(mesh, geom=list(mesh.verts)+list(mesh.edges)+list(mesh.faces),
                               plane_co=center, plane_no=normal, clear_outer=sleeve is None)
        if sleeve is not None:
            # A diagonal wrist plane also passes through the feet on intact bodies.
            waist, neck = sleeve
            axis, point = Vector(normal), Vector(center)
            outside = [v for v in mesh.verts if waist <= v.co.z <= neck
                       and (v.co - point).dot(axis) > 1e-6]
            bmesh.ops.delete(mesh, geom=outside, context='VERTS')
        if not mesh.faces:
            raise ValueError(f"Cut removed {obj.name}")
        mesh.to_mesh(obj.data)
    finally:
        mesh.free()
    obj.data.update()


def tuck_collar(obj, neck, margin):
    # A cropped full-body anchor often retains part of the original chin.
    # Ease the cut rim inside its replacement without narrowing the shoulders.
    xyz = vertices(obj)
    t = np.clip((xyz[:, 2] - neck + margin) / (2*margin), 0, 1)
    inside = t > 0
    if not inside.any():
        raise ValueError("No collar below the head")
    center = np.median(xyz[inside, :2], axis=0)
    weight = t*t*(3-2*t)
    xyz[:, :2] += (center - xyz[:, :2]) * (0.46*weight[:, None])
    obj.data.vertices.foreach_set("co", xyz.ravel())
    obj.data.update()


def copy_mesh(obj, name):
    new = obj.copy()
    new.name = name
    new.data = obj.data.copy()
    bpy.context.collection.objects.link(new)
    return new


def connect_hands(parts, path, neck, waist, load):
    # The projection along a lowered sleeve isolates the glove from the hips.
    upper = parts["Upper"]
    xyz = vertices(upper)
    if "Lower" not in parts:
        xyz = xyz[xyz[:, 2] >= waist]
    if "Head" not in parts:
        xyz = xyz[xyz[:, 2] <= neck]
    if not len(xyz):
        raise ValueError("Empty arm region")
    sleeve = (waist if "Lower" not in parts else -1, neck if "Head" not in parts else 2)
    prototype = load(path, "Glove.L")
    for side, sign in (("Hand.L", 1), ("Hand.R", -1)):
        glove = prototype if sign == 1 else copy_mesh(parts["Hand.L"], "Glove.R")
        if sign == 1:
            glove.data.transform(Matrix.Rotation(-0.59, 4, 'Y'))
        else:
            glove.data.transform(Matrix.Diagonal((-1, 1, 1, 1)))
            glove.data.flip_normals()
        axis = np.array([sign, 0, -0.62])
        distance = xyz @ axis
        peak = distance.max()
        length = (neck-waist)*0.34
        cut = peak-length
        tip = xyz[distance > cut-0.04]
        if len(tip) < 6 or np.min(tip[:, 0]*sign) < 0.13:
            raise ValueError("Cannot identify isolated hands on upper mesh")
        trim(upper, axis*cut/(axis@axis), axis, sleeve)
        fit(glove, (tip.min(axis=0), tip.max(axis=0)))
        parts[side] = glove


def assemble(body, args, neck, waist, load):
    # Preserve the original surface through unedited regions. The only cuts
    # there are at boundaries with a replacement or a new wrist.
    parts = {}
    joints = []
    reference = vertices(body)
    margin = min(0.045, 0.1*min(waist, neck-waist, 1.8-neck))
    # Adjacent unchanged bands remain one surface to avoid coplanar duplicates.
    specs = [("Upper", args.upper, waist if args.lower or args.upper else 0.,
              neck if args.head or args.upper else 1.8)]
    if args.lower or args.upper:
        specs.insert(0, ("Lower", args.lower, 0., waist))
        joints.append(("Lower", "Upper"))
    if args.head or args.upper:
        specs.append(("Head", args.head, neck, 1.8))
        joints.append(("Upper", "Head"))
    for name, path, bottom, top in specs:
        region = reference[(reference[:, 2] >= bottom) & (reference[:, 2] <= top)]
        if len(region) < 4:
            raise ValueError(f"No reference points for {name}")
        if path:
            obj = load(path, name)
            lo, hi = region.min(axis=0), region.max(axis=0)
            lo[2] = max(0., bottom-margin)
            hi[2] = min(1.8, top+margin)
            fit(obj, (lo, hi))
        else:
            obj = copy_mesh(body, name)
            if bottom > 0:
                trim(obj, (0, 0, bottom-margin), (0, 0, -1))
            if top < 1.8:
                trim(obj, (0, 0, top+margin), (0, 0, 1))
            if name == "Upper" and args.head:
                tuck_collar(obj, neck, margin)
        parts[name] = obj
    bpy.data.objects.remove(body, do_unlink=True)
    if args.hands:
        connect_hands(parts, args.hands, neck, waist, load)
        joints.extend([("Upper", "Hand.L"), ("Upper", "Hand.R")])
    if args.hair:
        hair = load(args.hair, "Hair")
        scalp = "Head" if "Head" in parts else "Upper"
        head = vertices(parts[scalp])
        head = head[head[:, 2] >= neck]
        lo, hi = head.min(axis=0), head.max(axis=0)
        depth = np.ptp(vertices(hair), axis=0)
        if depth[0] < 1e-5:
            raise ValueError("Hair is flat")
        lo[2] = max(neck, hi[2] - depth[2]*(hi[0]-lo[0])/depth[0])
        fit(hair, (lo-0.025, hi+0.025))
        parts["Hair"] = hair
        joints.append((scalp, "Hair"))
    return parts, joints


def finish(parts, joints, budget, reduce):
    priority = {"Head": 38, "Upper": 35, "Lower": 27, "Hand.L": 7, "Hand.R": 7, "Hair": 14}
    priority["Upper"] += sum(priority[k] for k in ("Head", "Lower") if k not in parts)
    total = sum(priority[key] for key in parts)
    if any(budget*priority[key]//total < 24 for key in parts):
        raise ValueError("Triangle budget too small for the requested parts")
    for key, obj in parts.items():
        obj["maha_part"] = "Body" if key == "Upper" and "Lower" not in parts else key
        reduce(obj, budget*priority[key]//total)
    # Require physical contact after decimation, not just intersecting boxes.
    trees = {}
    for key, obj in parts.items():
        mesh = obj.data
        trees[key] = BVHTree.FromPolygons([v.co[:] for v in mesh.vertices],
                                          [t.vertices[:] for t in mesh.loop_triangles],
                                          all_triangles=True, epsilon=1e-5)
    for a, b in joints:
        pairs = trees[a].overlap(trees[b])
        print(f"Seam {a}/{b}: {len(pairs)} triangle contacts")
        if not pairs:
            raise ValueError(f"No contact between {a} and {b}. Check sheet alignment and cuts.")
