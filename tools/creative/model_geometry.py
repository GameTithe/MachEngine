"""Original, editable mesh parts for the MachStudio Blender provider."""
from math import cos, sin, pi, tau

import bmesh
import bpy
from mathutils import Vector, Matrix


def _linear(rgb):
    def channel(value):
        v = value / 255
        return v / 12.92 if v <= .04045 else ((v + .055) / 1.055) ** 2.4
    return tuple(channel(c) for c in bytes.fromhex(rgb[1:]))


def _mix(a, b, amount):
    return tuple((1 - amount) * x + amount * y for x, y in zip(a, b))


SURFACES = {"Alloy": (.53, .31), "Enamel": (.08, .24), "Matte": (0, .67)}


def material(name, color, surface):
    mat = bpy.data.materials.new(name)
    mat.diffuse_color = (*color, 1)
    mat.use_nodes = True
    mat.use_backface_culling = True
    shader = mat.node_tree.nodes.get("Principled BSDF")
    shader.inputs["Base Color"].default_value = mat.diffuse_color
    shader.inputs["Metallic"].default_value, shader.inputs["Roughness"].default_value = SURFACES[surface]
    mat["surface"] = surface
    return mat


def palette(spec):
    gem, trim, wrap = (_linear(spec[k]) for k in ("primary", "secondary", "accent"))
    white, black = (1, 1, 1), (0, 0, 0)
    colors = {
        "Crystal": (gem, "Enamel"), "Quartz": (_mix(gem, white, .24), "Enamel"),
        "Depth": (_mix(gem, black, .73), "Enamel"),
        "Trim": (trim, "Alloy"), "Polish": (_mix(trim, white, .18), "Alloy"),
        "Bronze": (_mix(trim, black, .76), "Alloy"),
        "Leather": (wrap, "Matte"), "Cord": (_mix(wrap, white, .041), "Matte"),
        "Shadow": (_mix(wrap, black, .68), "Matte"),
        "Edge": (_linear("#E0EBFC"), "Alloy"), "Steel": (_linear("#91ADC7"), "Alloy"),
        "Channel": (_linear("#4A5A78"), "Alloy"),
    }
    return {name: material(name, *props) for name, props in colors.items()}


class Workshop:
    def __init__(self, spec):
        self.materials = palette(spec)
        self.ornate = spec["detail"] == "ornate"
        self.variant = spec["seed"] % 3
        self.parts = []

    def mesh(self, name, vertices, faces, colors, bevel=0):
        data = bpy.data.meshes.new(name)
        data.from_pydata(vertices, [], faces)
        if isinstance(colors, str):
            colors = [colors] * len(faces)
        slots = list(dict.fromkeys(colors))
        for color in slots:
            data.materials.append(self.materials[color])
        for face, color in zip(data.polygons, colors, strict=True):
            face.material_index = slots.index(color)
        bm = bmesh.new()
        bm.from_mesh(data)
        bmesh.ops.recalc_face_normals(bm, faces=list(bm.faces))
        if bevel:
            bmesh.ops.bevel(bm, geom=list(bm.edges), offset=bevel, segments=1,
                            affect="EDGES", clamp_overlap=True)
        if not all(e.is_manifold for e in bm.edges):
            raise ValueError("Open edges in " + name)
        bm.to_mesh(data)
        bm.free()
        data.update()
        obj = bpy.data.objects.new(name, data)
        bpy.context.collection.objects.link(obj)
        self.parts.append(obj)
        return obj

    def loft(self, name, rings, color, *, facets=(), bevel=0, closed=False):
        n, last = len(rings[0]), len(rings) - 1
        faces, colors = [list(range(n)), list(range(last * n, (last + 1) * n))], [color, color]
        if closed:
            faces, colors = [], []
        for row in range(last + int(closed)):
            for k in range(n):
                a, b = row * n + k, row * n + (k + 1) % n
                end = n * len(rings)
                faces.append((a, b, (b+n) % end, (a+n) % end))
                colors.append(facets[k % len(facets)] if facets else color)
        return self.mesh(name, [v for ring in rings for v in ring], faces, colors, bevel)

    def lathe(self, name, profile, color, *, n=12, center=(0, 0), facets=(), angle=0):
        cx, cy = center
        rings = [[(cx + r * cos(angle + i * tau / n), cy + r * sin(angle + i * tau / n), h)
                  for i in range(n)] for h, r in profile]
        return self.loft(name, rings, color, facets=facets)

    def band(self, z, r, h, color="Trim", *, center=(0, 0)):
        self.lathe("Collar", [(z-h/2, .88*r), (z-h*.30, r), (z+h*.30, r), (z+h/2, .88*r)],
                   color, center=center)

    def plate(self, name, points, y, thickness, color, bevel=0):
        rings = [[(x, y + side * thickness / 2, z) for x, z in points] for side in (-1, 1)]
        return self.loft(name, rings, color, bevel=bevel)

    def block(self, name, center, size, color, bevel=0):
        x, y, z = center
        a, b, c = size
        corners = [(x+i*a/2, z+k*c/2) for i, k in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
        return self.plate(name, corners, y, b, color, bevel)

    def rod(self, name, p, q, radius, color, n=10):
        direction = Vector(q)-Vector(p)
        rotation = direction.to_track_quat("Z", "Y").to_matrix().to_4x4()
        obj = self.lathe(name, [(0, radius), (direction.length, radius)], color, n=n)
        obj.data.transform(Matrix.Translation(Vector(p)) @ rotation)

    def ring(self, x, z, radius, width):
        rings = []
        for i in range(24):
            a = tau*i/24
            rings.append([(x + width*sin(b), cos(a)*(radius + width*cos(b)),
                           z + sin(a)*(radius + width*cos(b))) for b in (tau*j/10 for j in range(10))])
        self.loft("Handle ring", rings, "Trim", closed=True)

    def scroll(self, x, y, z, radius, mirror, *, up=1):
        rings = []
        for step in range(15):
            t = step/14
            a = pi * (1.03 - 1.64*t)
            r, w = radius*(1 - .57*t), radius*(.32 - .25*t)
            rings.append([(x + mirror*cos(a)*(r+u*w), y+v*w, z+up*sin(a)*(r+u*w))
                          for u, v in ((0,1), (-1,.5), (-1,-.5), (0,-1), (1,-.5), (1,.5))])
        self.loft("Scrolled trim", rings, "Trim",
                  facets=("Trim", "Bronze", "Trim", "Polish", "Trim", "Polish"))

    def jewel(self, x, y, z, width, height, depth, side):
        """A raised lozenge with distinct crown, girdle and facet colors."""
        outline = [(0, 1), (-.88, .15), (-.69, -.44), (0, -1), (.69, -.44), (.88, .15)]
        seat = [(x + a*width*1.28, z + b*height*1.2) for a, b in outline]
        self.plate("Crystal bezel", seat, y, depth * .72, "Trim", depth * .12)
        if self.ornate:
            inset = [(x+a*width*1.1, z+b*height*1.076) for a,b in outline]
            self.plate("Inset", inset, y+side*depth*.35, depth*.12, "Bronze", depth*.025)
        rings = [[(x+a*width*r, y+side*d*depth, z+b*height*r) for a, b in outline]
                 for d, r in ((.20, .94), (.44, 1), (1, .5))]
        self.loft("Cut crystal", rings, "Crystal", facets=("Quartz", "Crystal", "Depth",
                                                         "Depth", "Crystal", "Quartz"))

    def haft(self, bottom, top, radius):
        self.lathe("Leather grip", [(bottom, radius * .94), (bottom + .018, radius),
                                    (top - .018, radius), (top, radius * .94)], "Leather")
        self.band(bottom, radius * 1.25, .016)
        self.band(top, radius * 1.25, .016)
        if self.ornate:
            turns = 6 + self.variant
            rings = []
            for i in range(12 * turns + 1):
                a = tau * i / 12
                h = bottom + .014 + (top - bottom - .028) * i / (12 * turns)
                rings.append([(cos(a) * radius * r, sin(a) * radius * r, h + dz)
                              for r, dz in ((.94, -.004), (1.07, -.003), (1.07, .003), (.94, .004))])
            self.loft("Helical wrap", rings, "Cord")
        self.lathe("Pommel", [(bottom-.077, .003), (bottom-.045, .025),
                              (bottom-.031, .037), (bottom-.016, .026), (bottom, .024)],
                   "Trim", n=8, facets=("Trim", "Polish", "Trim", "Bronze"))
        for side in (-1, 1):
            self.jewel(0, side*.029, bottom-.032, .014, .021, .010, side)

    def blade(self, z, height, width):
        # An actual recessed fuller and two sharpened bevels, not a flat outline.
        profile = [(-1, 0), (-.65, -.8), (-.28, -1), (-.21, -.81),
                   (.21, -.81), (.28, -1), (.65, -.8), (1, 0)]
        profile += [(-x, -y) for x, y in profile[1:-1]]
        sections = [(0, .72, .85), (.052, 1, 1), (.083, .78, 1), (.15, .7, 1),
                    (.21, .86, 1), (.26, .74, 1), (.45, .6, .9), (.74, .54, .8),
                    (.82, .63, .74), (.90, .42, .56), (.995, .026, .04)]
        rings = [[(x*width*w, y*width*.235*d, z+height*h) for x, y in profile] for h, w, d in sections]
        facets = ("Edge", "Steel", "Channel", "Crystal", "Channel", "Steel", "Edge")
        obj = self.loft("Fullered blade", rings, "Edge", facets=facets)
        if self.ornate:
            tip = obj.data.materials.find("Edge")
            for face in obj.data.polygons:
                if face.center.z > z+height*.82 and face.material_index != tip:
                    face.material_index = obj.data.materials.find("Steel")
            for side in (-1, 1):
                self.jewel(0, side*width*.155, z+height*.815, width*.135, height*.031, width*.061, side)

    def wings(self, z, scale=1):
        for mirror in (-1, 1):
            for index in range(4 if self.ornate else 1):
                # The quill follows a rising quadratic arc. Each feather has a distinct ridge.
                length = (.192 - .021 * index) * scale
                rings = []
                for t, radius in ((0, .85), (.32, 1), (.55, 1), (.74, .84), (.9, .5), (1, .05)):
                    x = mirror * (scale * .018 + t * length)
                    h = z + scale * (.012 - .009*index + (.076 - .011*index + .005*self.variant) * t**3
                                     - (.019 + .021*index) * t)
                    rings.append([(x, y*radius*scale, h+v*radius*scale) for y, v in
                                  ((0, .025), (.017, .007), (.017, -.008), (0, -.022),
                                   (-.017, -.008), (-.017, .007))])
                self.loft("Swept feather", rings, "Trim",
                          facets=("Polish", "Trim", "Bronze", "Bronze", "Trim", "Polish"))

    def guard(self, z, scale=1):
        outline = [(0, .113), (-.027, .065), (-.061, .029), (-.045, -.033), (0, -.083),
                   (.045, -.033), (.061, .029), (.027, .065)]
        self.plate("Crossguard", [(x*scale, z+h*scale) for x, h in outline], 0, .059*scale,
                   "Trim", .007*scale)
        for side in (-1, 1):
            self.jewel(0, side*.033*scale, z+.006*scale, .035*scale, .051*scale, .024*scale, side)
            if self.ornate:
                for mirror in (-1, 1):
                    self.scroll(mirror*.067*scale, side*.019*scale, z-.030*scale, .028*scale, mirror)
                self.plate("Spire", [(0, z+.124*scale), (-.018*scale, z+.069*scale),
                                     (0, z+.081*scale), (.018*scale, z+.069*scale)],
                           side*.014*scale, .014*scale, "Polish", .001*scale)

    def sword(self):
        self.haft(-.093, .093, .022)
        self.blade(.15, .695, .059)
        self.wings(.155)
        self.guard(.155)

    def long_handle(self):
        self.haft(-.114, .114, .021)
        for side in (-1, 1):
            self.rod("Shaft", (0, 0, .11*side), (0, 0, .426*side), .017, "Leather")
            for z in (.122, .39, .426):
                self.band(side*z, .024, .022)
            if self.ornate:
                for z in (.15, .362):
                    self.band(side*z, .020, .006, "Crystal")
        self.lathe("Ferrule", [(-.49, .003), (-.43, .026), (-.414, .022)], "Trim")

    def spear(self):
        self.long_handle()
        self.blade(.442, .31, .053)
        self.wings(.47, .53)
        self.guard(.47, .7)

    def staff(self):
        self.long_handle()
        self.guard(.48, .78)
        for mirror in (-1, 1):
            shape = [(.006, .464), (.116, .524), (.125, .636), (.083, .70),
                     (.087, .585), (.042, .545)]
            self.plate("Sun fork", [(a*mirror, b) for a,b in shape], 0, .042, "Trim", .006)
            if self.ornate:
                self.band(.641, .027, .009, "Bronze", center=(.104*mirror, 0))
        self.lathe("Focus", [(.48, .012), (.59, .062), (.644, .069), (.727, .006)], "Crystal",
                   n=8, facets=("Depth", "Crystal", "Quartz", "Crystal"))

    def axe(self):
        self.haft(-.117, .116, .025)
        self.rod("Shaft", (0, 0, .10), (0, 0, .58), .022, "Leather")
        for z in (.138, .36, .396, .58):
            self.band(z, .03, .026)
        self.lathe("Top spike", [(.57, .032), (.657, .002)], "Trim")
        cheek = [(-.182, .504), (-.032, .559), (.087, .562), (.161, .598), (.219, .63),
                 (.241, .532), (.232, .417), (.195, .306), (.155, .39), (.077, .422),
                 (-.025, .421), (-.09, .479)]
        self.plate("Axe cheek", cheek, 0, .059, "Steel", .011)
        edge = [(.219,.63), (.277,.55), (.282,.449), (.25,.37), (.195,.306),
                (.215,.425), (.213,.535)]
        self.plate("Cutting edge", edge, 0, .032, "Edge", .006)
        for side in (-1, 1):
            if self.ornate:
                self.plate("Inlay", [(.045,.49), (.133,.56), (.185,.575), (.173,.536), (.106,.491),
                                     (.176,.471), (.186,.431), (.12,.439)],
                           side*.029, .005, "Trim", .001)
        self.guard(.49)

    def shield(self):
        self.rod("Shield grip", (0, 0, -.145), (0, 0, .145), .023, "Leather")
        for z in (-.138, .138):
            self.rod("Bracket", (0, 0, z), (0, -.11, z), .023, "Trim")
        outline = [(0,.48), (-.17,.406), (-.365,.36), (-.322,-.084), (-.239,-.266),
                   (0,-.51), (.239,-.266), (.322,-.084), (.365,.36), (.17,.406)]
        for name, size, y, depth, color in (("Shield rim", 1, -.11, .085, "Trim"),
                                           ("Shadow line", .91, -.15, .032, "Shadow"),
                                           ("Shield panel", .87, -.165, .032, "Leather")):
            self.plate(name, [(x*size, z*size) for x, z in outline], y, depth, color, .007)
        if self.ornate:
            for x, z in outline:
                self.rod("Rivet", (x*.943, -.143, z*.943), (x*.943, -.162, z*.943), .009, "Polish")
            for mirror in (-1, 1):
                self.plate("Wing crest", [(mirror*x,z) for x,z in
                           ((.03,.0), (.25,.275), (.23,.124), (.16,.04), (.222,.085),
                            (.195,-.02), (.049,-.097))], -.185, .035, "Trim", .005)
        self.jewel(0, -.193, 0, .155, .29, .072, -1)

    def chest(self):
        self.block("Case", (0, 0, .255), (.98, .62, .404), "Leather", .023)
        self.block("Base trim", (0, 0, .074), (1, .649, .083), "Trim", .016)
        self.block("Seam", (0, 0, .446), (1, .642, .040), "Bronze", .008)
        self.block("Lid rim", (0, 0, .477), (1.014, .653, .036), "Trim", .008)
        # Curved cross section of the lid and embossed straps.
        def lid(x, depth, scale, color):
            arc = [(.318 * cos(i*pi/14)*scale, .486+.197*sin(i*pi/14)*scale) for i in range(15)]
            self.loft("Arched lid" if x == 0 else "Arch strap",
                      [[(x+s*depth/2,y,z) for y,z in arc] for s in (-1,1)], color, bevel=.005)
        lid(0, .98, 1, "Leather")
        for side in (-1, 1):
            x = side * .357
            lid(x, .082, 1.080, "Trim")
            self.block("Strap", (x, 0, .25), (.081, .66, .373), "Trim", .011)
            for y in (-.265, .265):
                self.block("Foot", (side*.438, y, .05), (.13, .127, .1), "Bronze", .015)
            self.block("Hinge", (x, .33, .467), (.12, .048, .166), "Bronze", .012)
            self.rod("Hinge pin", (x-.08,.345,.468), (x+.08,.345,.468), .035, "Polish")
            if self.ornate:
                for z in (.155, .364):
                    self.rod("Rivet", (x,-.324,z), (x,-.342,z), .018, "Polish", n=8)
                self.rod("Handle mount", (side*.48,0,.354), (side*.521,0,.354), .061, "Trim")
                self.ring(side*.532, .231, .123, .019)
                for azimuth in (.19, .61, 1.04, 1.51, 2.07, 2.67):
                    normal = Vector((0, .318*cos(azimuth), .197*sin(azimuth)))
                    point = Vector((x, 0, .486)) + normal*1.08
                    self.rod("Stud", point - normal*.036, point + normal*.056, .017, "Polish")
        self.block("Latch", (0, -.334, .419), (.173, .062, .263), "Shadow", .021)
        self.jewel(0, -.368, .42, .089, .125, .06, -1)
        if self.ornate:
            for side in (-1,1):
                self.plate("Filigree", [(side*x,z) for x,z in
                           ((.075,.399), (.147,.435), (.243,.383), (.132,.335), (.078,.329))],
                           -.327, .035, "Trim", .005)
                self.plate("Filigree inlay", [(side*x,z) for x,z in
                           ((.093,.386), (.145,.414), (.205,.382), (.126,.351))],
                           -.345, .007, "Crystal", .002)
                self.scroll(side*.14, -.315, .303, .048, side, up=-1)
                self.scroll(side*.244, -.317, .156, .059, -side)
                self.plate("Foot crest", [(side*x,z) for x,z in
                           ((.404,.091), (.41,.022), (.465,.022), (.48,.091), (.437,.071))],
                           -.332, .027, "Trim", .004)
            self.jewel(0, -.319, .172, .042, .064, .022, -1)
            # Position the crest tangent to the arched cover so its lower point
            # does not disappear inside the lid.
            start = len(self.parts)
            self.jewel(0, -.006, 0, .07, .075, .032, -1)
            for side in (-1, 1):
                self.scroll(side*.116, -.006, 0, .056, side)
            tangent = Matrix.Translation((0, -.264, .596)) @ Matrix.Rotation(-.815, 4, "X")
            for obj in self.parts[start:]:
                obj.data.transform(tangent)

    def potion(self):
        profile = [(.016,.19), (.08,.265), (.201,.314), (.34,.312), (.459,.26),
                   (.554,.128), (.63,.103), (.711,.107)]
        self.lathe("Elixir", profile, "Crystal", n=12,
                   facets=("Crystal", "Crystal", "Depth", "Crystal", "Quartz", "Crystal"))
        self.lathe("Stopper", [(.705,.091), (.773,.101), (.818,.124), (.835,.101)], "Cord", n=12)
        for z, r, h in ((.041,.24,.082), (.617,.128,.052), (.724,.157,.08)):
            self.band(z, r, h)
        if self.ornate:
            self.band(.266, .329, .091, "Leather")
            for z in (.227, .305):
                self.band(z, .338, .025)
            self.jewel(0, -.334, .268, .084, .127, .063, -1)

    def crystal(self):
        self.lathe("Octagonal base", [(0,.29), (.05,.312), (.148,.265), (.204,.296)], "Leather", n=8)
        for z in (.052, .185):
            self.band(z, .31, .043)
        self.lathe("Prism", [(.17,.114), (.319,.188), (.731,.157), (.976,.006)], "Crystal", n=6,
                   facets=("Depth", "Crystal", "Quartz", "Crystal", "Depth", "Crystal"))
        if self.ornate:
            for i in range(6):
                a = tau*i/6 + self.variant*.1
                obj = self.lathe("Shard", [(0,.036), (.096,.078), (.231,.073), (.332 + .066*(i%2),.005)],
                                 "Crystal", n=6, facets=("Crystal", "Depth", "Quartz"))
                obj.data.transform(Matrix.Rotation(a, 4, "Z") @ Matrix.Translation((.179,0,.138)) @
                                   Matrix.Rotation(.36,4,"Y"))

    def pillar(self):
        self.block("Footing", (0,0,.062), (.67,.67,.124), "Leather", .031)
        self.block("Plinth", (0,0,.148), (.557,.557,.088), "Trim", .014)
        self.lathe("Shaft", [(.18,.265), (.284,.204), (.462,.172), (1.51,.159),
                             (1.698,.216), (1.76,.272)], "Leather", n=8, angle=pi/8,
                   facets=("Leather", "Cord"))
        for z in (.265, 1.686):
            self.band(z, .238, .053)
        self.block("Capital", (0,0,1.776), (.581,.581,.096), "Trim", .012)
        self.block("Crown", (0,0,1.85), (.648,.648,.076), "Leather", .016)
        if self.ornate:
            for i in range(4):
                angle = i*pi/2
                start = len(self.parts)
                self.block("Inlay", (0,-.154,.97), (.061,.021,1.23), "Trim", .009)
                self.block("Inlay core", (0,-.163,.97), (.032,.013,1.196), "Crystal", .005)
                self.jewel(0, -.173, 1.26, .082, .155, .046, -1)
                for obj in self.parts[start:]:
                    obj.data.transform(Matrix.Rotation(angle,4,"Z"))
