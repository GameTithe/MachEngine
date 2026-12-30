"""Create a bounded model from primitive descriptions in normalized, Z-up coordinates."""
from math import cos, pi, radians, sin, tau

import bpy
from mathutils import Euler, Matrix, Vector


COLORS = {"primary": "Crystal", "secondary": "Trim", "accent": "Leather", "steel": "Steel", "dark": "Shadow"}
FACETS = {"Crystal": ("Crystal", "Depth", "Crystal", "Quartz"),
          "Trim": ("Trim", "Bronze", "Trim", "Polish")}


def _solid(shop, item, name):
    kind = item["kind"]
    color = COLORS[item["material"]]
    # Even 32 mirrored tori remain below the 16k prop budget (64 × 20 × 6 × 2).
    n = 16 if shop.ornate else 8
    if kind == "box":
        return shop.block(name, (0, 0, 0), (1, 1, 1), color, .055 if shop.ornate else 0)
    if kind == "cylinder":
        profile = [(-.5,.45), (-.44,.5), (.44,.5), (.5,.45)] if shop.ornate else [(-.5,.5), (.5,.5)]
        return shop.lathe(name, profile, color, n=n)
    if kind == "crystal":
        return shop.lathe(name, [(-.5,.012), (-.25,.44), (.15,.5), (.5,.012)], color,
                          n=8 if shop.ornate else 6, angle=shop.variant*.172, facets=FACETS.get(color, ()))
    if kind == "torus":
        x, y, z = item["size"]
        radius = min(.22, max(.015, z/(x+y)))
        rings = []
        for i in range(n+4):
            angle = i*tau/(n+4)
            section = (j*tau/6 + shop.variant*.17 for j in range(6))
            rings.append([((.5-radius+radius*cos(b))*cos(angle), (.5-radius+radius*cos(b))*sin(angle),
                           .5*sin(b)) for b in section])
        return shop.loft(name, rings, color, closed=True)
    # Stable face order keeps repeated exports byte-identical in the AssetDB.
    # Blender's UV-sphere operator can return the same faces in different orders.
    if kind == "sphere":
        m = 8 if shop.ornate else 6
        vertices = [(0, 0, -.5), (0, 0, .5)]
        for row in range(1, m):
            r, z = .5*sin(pi*row/m), -.5*cos(pi*row/m)
            vertices += [(r*cos(i*tau/n), r*sin(i*tau/n), z) for i in range(n)]
        faces = []
        for i in range(n):
            a, b = 2+i, 2+(i+1)%n
            faces.append((0, b, a))
            for _ in range(m-2):
                faces.append((a, b, b+n, a+n))
                a, b = a+n, b+n
            faces.append((1, a, b))
    elif kind == "cone":
        vertices = [(.5*cos(i*tau/n), .5*sin(i*tau/n), -.5) for i in range(n)] + [(0, 0, .5)]
        faces = [list(reversed(range(n)))] + [(n, i, (i+1)%n) for i in range(n)]
    else:
        raise ValueError("Unknown primitive")
    obj = shop.mesh(name, vertices, faces, color)
    if kind == "sphere" and shop.ornate:
        for face in obj.data.polygons:
            face.use_smooth = True
    return obj


def assemble(shop, items):
    for index, item in enumerate(items):
        name = f"{index+1:02d} {item['kind'].title()}"
        obj = _solid(shop, item, name)
        # Match the requested local bounds even when the facet count changes.
        points = [v.co for v in obj.data.vertices]
        low = Vector(tuple(min(p[i] for p in points) for i in range(3)))
        high = Vector(tuple(max(p[i] for p in points) for i in range(3)))
        ratio = tuple(a/b for a,b in zip(item["size"], high-low))
        resize = Matrix.Diagonal((*ratio, 1)) @ Matrix.Translation(-(high+low)/2)
        rotation = Euler(tuple(radians(v) for v in item["rotation"]), "XYZ").to_matrix().to_4x4()
        obj.data.transform(Matrix.Translation(item["center"]) @ rotation @ resize)
        obj.data.update()
        if item["mirror"]:
            reflected = bpy.data.objects.new(name + " reflected", obj.data.copy())
            bpy.context.collection.objects.link(reflected)
            reflected.data.transform(Matrix.Diagonal((-1, 1, 1, 1)))
            reflected.data.flip_normals()
            reflected.data.update()
            shop.parts.append(reflected)
