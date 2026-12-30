"""Bounded, editable AetherFX tool calls. All tracks use a one-second authoring timeline."""
from math import cos, pi, radians, sin


PREVIEW = {"slash": .39, "burst": .23, "lightning": .24, "aura": .51, "fire": .42}


def linear(code):
    def convert(channel):
        v = int(channel, 16) / 255
        return v / 12.92 if v <= .04045 else ((v + .055) / 1.055) ** 2.4
    return [convert(code[i:i+2]) for i in (1, 3, 5)] + [1]


def track(*keys):
    return dict(value=keys[0][1], track=[dict(time=t, value=v) for t, v in keys])


class Graph:
    def __init__(self, spec):
        self.spec = spec
        self.color, self.accent = linear(spec["color"]), linear(spec["accent"])
        self.calls = [("create_effect", dict(name="Mach · " + spec["style"].title(), seed=spec["seed"],
                                            duration=1, time_scale=1 / spec["duration"]))]
        self.glow, self.density, self.width, self.hue = [], [], [], []
        for name, start, end in (("activation", 0, .15), ("peak", .15, .48), ("decay", .48, 1)):
            self.calls.append(("set_timeline_phase", dict(name=name, start=start, end=end)))
        for role, name in (("primary", "Energy"), ("secondary", "Shards"), ("aftermath", "Wake")):
            self.calls.append(("create_layer", dict(id=role, role=role, name=name)))
        self.node("texture", "soft", width=64, height=64, graph=dict(nodes=[
            dict(id="r", op="gradient_radial", params=dict(radius=.50, falloff="quadratic"))], output="r"))
        if spec["style"] != "aura":
            self.node("force", "gravity", force_type="gravity", strength=6.2)

    def node(self, kind, name, layer=None, inputs=None, **params):
        item = dict(type=kind, id=name, parameters=params)
        if layer:
            item["layer"] = layer
        if inputs:
            item["inputs"] = inputs
        self.calls.append(("create_node", item))
        if "color" in params:
            self.hue.append((name, "color"))
        if "emissive" in params:
            self.glow.append((name, "emissive"))
        if kind == "light":
            self.glow.append((name, "intensity"))
        if kind in ("trail", "beam"):
            self.width.append((name, "width"))
        if kind == "emitter" and params.get("burst_count", 0) != 1:
            self.density.append((name, "burst_count" if "burst_count" in params else "rate"))

    def camera(self, eye, target):
        self.node("camera", "camera", position=eye, target=target, fov=36)

    def particles(self, name, layer, tint, emitter, inputs=None, **particle):
        values = dict(max_particles=512, color=tint, blend="additive", soft_particle_distance=.04)
        self.node("particle_system", name, layer, inputs or {"sprite": "soft"}, **(values | particle))
        source = dict(shape="point", rate=0) | emitter
        self.node("emitter", "emit_" + name, layer, {"particle": name}, **source)

    def sparks(self, center, time, count=52, speed=3.2):
        self.particles("embers", "secondary", self.accent,
                       dict(shape="sphere", radius=.06, position=center, direction=[0, 0, 0], velocity=speed,
                            velocity_variance=speed * .53, burst_times=[time], burst_count=count),
                       dict(sprite="soft", forces=["gravity"]), lifetime=.35, lifetime_variance=.11,
                       drag=2.2, size=.047, size_variance=.02, emissive=4.2, render_mode="stretched_billboard",
                       velocity_stretch=.74, size_over_life=[[0, 1], [.68, .73], [1, .1]],
                       opacity_over_life=[[0, .94], [.42, 1], [1, 0]])

    def control(self, name, label, bindings, *, value=1, low=0, high=3, hue=False):
        self.calls.append(("add_control", dict(
            id=name, label=label, group="Global", min=low, max=high, default=0 if hue else 1, value=value,
            step=1 if hue else .01, unit="deg" if hue else "x",
            bindings=[dict(node=node, parameter=key, op="hue_shift" if hue else "multiply")
                      for node, key in bindings])))

    def finish(self):
        self.control("glow", "Core glow", self.glow, value=self.spec["intensity"])
        self.control("sparks", "Spark density", self.density, value=self.spec["density"])
        self.control("hue", "Element hue", self.hue, value=0, low=-180, high=180, hue=True)
        if self.width:
            self.control("width", "Stroke width", self.width, low=.1)
        # The compiled playback speed must remain in [0.1, 8] even after a workbench edit.
        seconds = self.spec["duration"]
        self.control("speed", "Speed", [("$effect", "time_scale")],
                     low=max(.25, .11 * seconds), high=min(4, 7.99 * seconds))
        return self.calls


def feather(g):
    # DX12 samples a ribbon's material. AetherFX's preview renderer feathers trails itself.
    g.node("texture", "feather", width=8, height=64, graph=dict(nodes=[
        dict(id="soft", op="shape", params=dict(shape="rounded_box", radius=.25, aspect=4, softness=.25))],
        output="soft"))
    g.node("material", "silk", inputs={"base_texture": "feather"}, blend="additive", depth_fade=.045)


def slash(g):
    g.camera([.35, 2.85, 2.35], [0, 1.15, -.83])
    feather(g)
    angle, slope = radians(g.spec["arc"]), radians(g.spec["tilt"])

    def sweep(radius, delay, offset, bend=0):
        def point(u):
            theta = (.5 - u) * angle
            x = sin(theta) * radius
            return [x * cos(slope), 1.15 + x * sin(slope) + offset + bend * sin(u * pi),
                    -.16 - radius * cos(theta)]
        return track(*[(delay + i / 60, point(i / 25)) for i in range(26)])

    blade = sweep(1.28, .015, 0)
    g.node("curve", "blade", "primary", position=blade)
    g.node("curve", "silhouette", "primary", position=sweep(1.33, .023, .008, .012))
    g.node("curve", "after", "aftermath", position=sweep(.98, .054, -.074, .048))
    g.node("curve", "crest", "aftermath", position=sweep(1.58, .052, .026, -.062))
    for name, path, color, width, glow, life, alpha in (
        ("veil", "blade", g.color, .45, .35, .4, .43),
        ("echo", "silhouette", g.color, .34, .94, .38, .76),
        ("wave", "blade", g.color, .21, 1.48, .39, .89),
        ("edge", "blade", [v * .67 + .33 for v in g.color], .04, 1.8, .37, .95),
        ("wisps", "after", g.color, .051, 1.65, .3, .72),
        ("gold", "crest", g.accent, .028, 1.55, .31, .91),
    ):
        principal = path in ("blade", "silhouette")
        width_track = track((0, 0), (.15, width * .7), (.33, width), (.42, width), (.68, width * .2), (.82, 0))
        g.node("trail", name, "primary" if principal else "aftermath",
               dict(source=path, material="silk"), width=width_track, color=color, lifetime=life, emissive=glow,
               min_vertex_distance=.009, noise_amplitude=0 if principal else .007,
               taper=[[0, .03], [.18, .74], [.4, 1], [.67, .68], [.84, .11], [.96, 0], [1, 0]],
               opacity_over_life=[[0, alpha], [.4, alpha], [.76, .51 * alpha], [.96, 0], [1, 0]])
    g.node("mesh", "flake", primitive="shard", variants=6, irregularity=.54, visible=False)
    g.particles("chips", "secondary", g.accent, dict(shape="sphere", radius=.16, position=blade,
                direction=[-.3, .46, -.36],
                spread=90, rate=83, start_time=.052, duration=.36, velocity=1.86, velocity_variance=1.14),
                dict(mesh="flake", forces=["gravity"]), render_mode="mesh", orientation="tumble",
                angular_velocity=175, mesh_scale=[.5, 1.8, .38], size=.073, size_variance=.04, drag=1.75,
                lifetime=.44, lifetime_variance=.13, emissive=1.8,
                size_over_life=[[0, .28], [.12, 1], [.55, .82], [1, 0]])
    g.particles("mist", "aftermath", g.color, dict(shape="sphere", radius=.18, position=blade,
                direction=[0, 0, 0], velocity=1.08,
                velocity_variance=.73, rate=174, duration=.418), lifetime=.29, lifetime_variance=.1, drag=2,
                size=.046, size_variance=.023, emissive=2.5, opacity_over_life=[[0, .42], [.5, .92], [1, 0]])
    g.sparks([0, 1.15, -1.41], .213, 33, 3.2)
    g.node("light", "flash", "primary", position=blade, color=g.color, radius=1.6,
           intensity=track((0, 0), (.16, 2.2), (.28, 3.6), (.45, .9), (.57, 0)))


def ring(g, rune=False):
    nodes = [dict(id="band", op="ring", params=dict(radius=.419, thickness=.016, softness=.015))]
    if rune:
        nodes.extend([
            dict(id="inside", op="ring", params=dict(radius=.34, thickness=.007, softness=.009)),
            dict(id="beads", op="spokes", params=dict(count=51, inner_radius=.356, outer_radius=.393,
                                                       width=.004, softness=.006)),
            dict(id="circle", op="math", params=dict(mode="max"), inputs=dict(a="inside", b="band")),
            dict(id="halo", op="math", params=dict(mode="max"), inputs=dict(a="circle", b="beads"))])
    g.node("texture", "ring", width=192, height=192, graph=dict(nodes=nodes, output=nodes[-1]["id"]))


def burst(g):
    center = [0, 1.05, 0]
    g.camera([.2, 1.65, 3.74], center)
    ring(g)
    g.particles("shock", "primary", g.color, dict(position=center, velocity=0, burst_count=1),
                dict(sprite="ring"), lifetime=.5, size=2.1, emissive=1.68,
                size_over_life=[[0, .06], [.18, .48], [.54, .88], [1, 1]],
                opacity_over_life=[[0, 1], [.31, .72], [1, 0]])
    g.particles("flash", "primary", g.color, dict(position=center, velocity=0, burst_count=1),
                lifetime=.41, size=1.36, emissive=3.2,
                size_over_life=[[0, .42], [.26, 1], [.76, .41], [1, 0]])
    g.particles("rays", "aftermath", g.color, dict(shape="sphere", position=center, radius=.11,
                direction=[0, 0, 0], burst_count=43, velocity=3.6, velocity_variance=2.1),
                size=.076, size_variance=.044, lifetime=.53, lifetime_variance=.25, emissive=3.3,
                drag=3.76, render_mode="stretched_billboard", velocity_stretch=1.65)
    g.node("mesh", "fragments", primitive="crystal", variants=6, irregularity=.52, visible=False)
    g.particles("shards", "secondary", g.accent, dict(shape="sphere", position=center, radius=.17,
                direction=[0, 0, 0], burst_count=24, velocity=3.45, velocity_variance=1.73),
                dict(mesh="fragments", forces=["gravity"]), render_mode="mesh", orientation="velocity",
                angular_velocity=187, mesh_scale=[.46, 1.67, .49], size=.112, size_variance=.054, drag=3.1,
                lifetime=.46, lifetime_variance=.18, emissive=1.1,
                size_over_life=[[0, .42], [.1, 1], [.46, .66], [1, 0]])
    g.sparks(center, .031, 66, 4.8)
    g.node("light", "shine", "primary", position=center, color=g.color, radius=2.3,
           intensity=track((0, 0), (.04, 6), (.18, 3), (.41, 0)))


def lightning(g):
    g.camera([.39, 2.2, 6.32], [0, 1.4, 0])
    strike = [0, .045, 0]
    g.node("beam", "bolt", "primary", origin=[.37, 3.12, .09], target=strike, color=g.color,
           start_time=.075, duration=.42, segments=12, detail=3, noise_amplitude=.23, noise_taper=.13,
           width_profile="bulge", width_variance=.32, jitter_rate=28, afterglow=.068,
           branching=4, branch_depth=2, branch_width=.5, branch_intensity=.52,
           intensity_noise=.39, flicker=.42, flicker_frequency=47, impact_flare=.49,
           width=track((0, .01), (.12, .16), (.22, .107), (.4, .06), (.49, 0)),
           emissive=track((0, 0), (.094, 10), (.18, 4.2), (.29, 8.9), (.47, 0)),
           core_width=.14, glow_width=2.72)
    for side in (-1, 1):
        g.node("beam", "fork_a" if side < 0 else "fork_b", "aftermath", origin=strike,
               target=[side * 1.27, .06, side * .51], color=g.color, start_time=.14, duration=.24,
               segments=8, detail=2, branching=2, noise_amplitude=.121, width_profile="taper_both",
               width_variance=.37, flicker=.47, jitter_rate=23, core_width=.18, glow_width=2.4,
               width=track((0, .015), (.19, .079), (.38, 0)), emissive=3.7)
    ring(g)
    g.node("decal", "discharge", "aftermath", dict(texture="ring"), position=[0, .016, 0], color=g.color,
           emissive=1.5, shape="rect", blend="additive", fade_in=.08, fade_out=.44, start_time=.1, duration=.62,
           size=track((0, [.36, .36]), (.36, [2.36, 2.36]), (.73, [3, 3])))
    g.sparks(strike, .12, 85, 5.7)
    g.node("light", "surge", "primary", position=[0, .3, 0], color=g.color, radius=2.65,
           intensity=track((0, 0), (.08, 1.5), (.16, 6.1), (.36, 1.1), (.62, 0)))


def aura(g):
    g.camera([.4, 3.28, 3.84], [0, .46, 0])
    ring(g, True)
    feather(g)
    for i in range(3):
        def point(u):
            angle = 2 * pi * (.91 * u + i/3)
            radius = .92 - .29 * u
            return [sin(angle) * radius, .09 + 1.2 * u, cos(angle) * radius]
        g.node("curve", f"rise{i}", "primary", position=track(*[(.04 + j/60, point(j/39)) for j in range(40)]))
        g.node("trail", f"wisp{i}", "primary", dict(source=f"rise{i}", material="silk"),
               width=.092, color=g.color, lifetime=.29, emissive=1.67,
               taper=[[0, .04], [.26, .88], [.58, .53], [1, 0]],
               opacity_over_life=[[0, .89], [.4, .88], [.8, .26], [1, 0]])
    for name, color, y, size, rotation in (("orbit", g.color, .02, 2.62, 73),
                                         ("crown", g.accent, .17, 1.97, -92)):
        g.node("decal", name, "primary", dict(texture="ring"), color=color, emissive=1.25,
               shape="rect", blend="additive", fade_in=.19, fade_out=.27, duration=1., position=[0, y, 0],
               size=track((0, [.11, .11]), (.2, [size, size]), (.84, [size * 1.06] * 2), (1, [size] * 2)),
               rotation=track((0, [0, 0, 0]), (1, [0, rotation, 0])))
    g.node("force", "vortex", force_type="vortex", strength=2.3, direction=[0, 1, 0])
    for name, layer, tint, size, velocity, rate in (("motes", "secondary", g.accent, .058, 2.8, 143),
                                                  ("glow", "aftermath", g.color, .081, 1.9, 153)):
        g.particles(name, layer, tint, dict(shape="ring", radius=.97, inner_radius=.53,
                    position=[0, .03, 0], rate=rate, start_time=.09, duration=.43, spread=8,
                    velocity=velocity, velocity_variance=.83), dict(sprite="soft", forces=["vortex"]),
                    lifetime=.42, lifetime_variance=.045, size=size, size_variance=size * .42,
                    render_mode="stretched_billboard", velocity_stretch=.41, emissive=2.1,
                    opacity_over_life=[[0, 0], [.31, 1], [.72, .72], [1, 0]])
    g.node("light", "pulse", "primary", position=[0, .3, 0], color=g.color, radius=1.9,
           intensity=track((0, 0), (.23, 3), (.74, 1.9), (1, 0)))


def fire(g):
    g.camera([.3, 1.46, 3.45], [0, .71, 0])
    g.node("texture", "heat", width=64, height=96, frames=16, graph=dict(nodes=[
        dict(id="tongue", op="fire_sim", params=dict(seed=53, sharpness=1.36, detail=3, substeps=3, loop=True)),
        dict(id="round", op="gradient_radial", params=dict(radius=.49, falloff="smooth")),
        dict(id="mask", op="math", params=dict(mode="multiply"), inputs=dict(a="tongue", b="round"))],
        output="mask"))
    g.node("force", "eddies", force_type="curl_noise", strength=1.43, frequency=1.8, speed=1.22)
    g.particles("flames", "primary", g.color, dict(shape="disc", position=[0, .31, 0], radius=.38,
                direction=[0, 1, 0], velocity=1.58, velocity_variance=.92, spread=16,
                rate=track((0, 0), (.05, 126), (.35, 117), (.54, 0))), dict(sprite="heat", forces=["eddies"]),
                lifetime=.36, lifetime_variance=.09, size=1.48, size_variance=.37, sprite_fps=22, opacity=.95,
                rotation_variance=17, angular_velocity_variance=27,
                size_over_life=[[0, .46], [.38, 1], [1, .33]], emissive=3.15, soft_particle_distance=.11)
    g.particles("coals", "aftermath", g.accent, dict(shape="disc", position=[0, .14, 0], radius=.32,
                velocity=2.26, velocity_variance=1.66, spread=22, duration=.38, rate=156),
                dict(sprite="soft", forces=["eddies"]), lifetime=.51, lifetime_variance=.1, size=.029,
                size_variance=.017, emissive=2.8, render_mode="stretched_billboard", velocity_stretch=.91)
    g.particles("heart", "secondary", g.accent, dict(shape="disc", position=[0, .18, 0], radius=.28,
                velocity=1.45, velocity_variance=.79, spread=18, duration=.43, rate=134),
                dict(sprite="heat", forces=["eddies"]), lifetime=.29, lifetime_variance=.07, size=.84,
                size_variance=.24, sprite_fps=23, rotation_variance=18, emissive=3.15, opacity=.78,
                opacity_over_life=[[0, .21], [.3, .9], [.63, .48], [1, 0]])
    g.sparks([0, .25, 0], .064, 39, 2.82)
    g.node("light", "blaze", "primary", position=[0, .57, 0], color=g.color, radius=2.36,
           flicker_amplitude=.27, flicker_frequency=13, intensity=track((0, 0), (.1, 4.1), (.44, 2.5), (.8, 0)))


def commands(spec):
    graph = Graph(spec)
    {"slash": slash, "burst": burst, "lightning": lightning, "aura": aura, "fire": fire}[spec["style"]](graph)
    return graph.finish()
