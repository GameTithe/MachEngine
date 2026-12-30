from hashlib import sha256
from importlib.util import find_spec
import json
import math
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

if __package__:
    from . import fx, fx_graph
else:
    import fx
    import fx_graph


class EffectRecipe(unittest.TestCase):
    def test_grip_height_and_explicit_world_offset(self):
        source = {"color": "#27dbad", "scale": 2}
        normalized = fx.validate(source)
        self.assertEqual(source, {"color": "#27dbad", "scale": 2})
        self.assertEqual(normalized["color"], "#27DBAD")
        self.assertEqual(normalized["offset"], [0, 0, -1.15])
        self.assertEqual(normalized, fx.validate(normalized))
        self.assertEqual(normalized["trigger"], "attack_started")
        explicit = fx.validate(dict(source, offset=[1, 2, 3]))
        self.assertEqual(explicit["offset"], [1, 2, 3])
        self.assertTrue(fx.validate({"style": "aura", "loop": True})["loop"])

    def test_only_custom_accepts_direction(self):
        prompt = {"style": "custom", "prompt": "  여섯 갈래로 갈라지는 잔광  "}
        self.assertEqual(fx.validate(prompt)["prompt"], prompt["prompt"].strip())
        for value in (None, "", "\n", "a\0b", "x" * 1601):
            with self.subTest(prompt=value), self.assertRaises(ValueError):
                fx.validate(dict(prompt, prompt=value))

    def test_reject_input_before_native_or_cloud_work(self):
        for spec in ([], {"style": []}, {"style": "template"}, {"style": "custom"},
                     {"style": "aura", "arc": 90}, {"style": "fire", "tilt": 0},
                     {"seed": True}, {"seed": 2**31}, {"duration": False}, {"duration": 3.01},
                     {"intensity": math.inf}, {"scale": math.nan}, {"density": 0},
                     {"color": "#456"}, {"accent": "red"}, {"arc": 221}, {"tilt": -61},
                     {"trigger": "hit", "loop": True}, {"trigger": "startup", "loop": 1},
                     {"trigger": "script"}, {"offset": [0, 0, 1001]}, {"offset": [True, 0, 0]},
                     {"offset": "0,0,0"}, {"prompt": "misplaced"}, {"script": "x"},
                     {"style": "custom", "prompt": "fire", "reference": "../local.png"},
                     {"path": "file.json"}, {"nodes": []}, {"command": "exe"}):
            with self.subTest(spec=spec), self.assertRaises(ValueError):
                fx.validate(spec)

    def test_slash_faces_negative_z_and_has_a_variable_sweep(self):
        def path(**params):
            calls = fx_graph.commands(fx.validate(params))
            node = next(node for op, node in calls if op == "create_node" and node["id"] == "blade")
            return [k["value"] for k in node["parameters"]["position"]["track"]]
        default = path()
        self.assertGreater(default[0][0], default[-1][0])
        self.assertGreater(default[0][1], default[-1][1])
        self.assertLess(default[len(default)//2][2], -1.3)
        self.assertGreater(path(tilt=-45)[-1][1], path(tilt=-45)[0][1])
        self.assertLess(path(arc=65)[0][0], default[0][0])


BINARY = Path(os.environ.get("MAHA_AETHERFX_ROOT", Path.home() / "MachAI/AetherFX")) / "build/bin/aetherfx.exe"


@unittest.skipUnless(BINARY.is_file() and find_spec("PIL"), "Requires the local MachFX installation")
class EffectRuntime(unittest.TestCase):
    def test_native_profiles_simulate_and_render(self):
        for style in fx_graph.PREVIEW:
            with self.subTest(style=style), tempfile.TemporaryDirectory() as temp:
                folder = Path(temp) / "이펙트"
                progress = []
                result = fx.generate({"style": style}, folder, progress=progress.append)
                self.assertEqual(len(progress), 2)
                data = (folder / "effect.json").read_bytes()
                self.assertEqual(result["sha256"], sha256(data).hexdigest())
                self.assertEqual(result["dropped"], 0)
                self.assertEqual(result["warnings"], 0)
                self.assertGreater(result["coverage"], 0)
                self.assertGreater(result["spawned"], 0)
                self.assertAlmostEqual(result["duration"], fx.STYLES[style][0])
                self.assertEqual({f.name for f in folder.iterdir()}, {"preview.png", "effect.json"})
                controls = {c["id"] for c in json.loads(data)["controls"]}
                self.assertTrue({"glow", "speed", "hue", "sparks"} <= controls)
                with self.assertRaises(ValueError):
                    fx.generate({"style": style}, folder)
                self.assertEqual((folder / "effect.json").read_bytes(), data)

    def test_custom_decal_is_visible_after_retiming_without_a_network_call(self):
        def local_graph(folder, brief, *, progress):
            import effect
            self.assertNotIn(str(folder), brief)
            self.assertIn("지면의 원", brief)
            # Keep the native review path, including its no-ground first-frame selection.
            data = dict(schema_version="0.1.0", name="Ring", duration=1, time_scale=2, seed=3,
                        layers=doc["layers"], nodes=nodes)
            return effect.draft(folder, json.dumps(data).encode(), progress=progress)

        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            fx.generate({"style": "lightning"}, folder / "base", progress=lambda _: None)
            doc = json.loads((folder / "base/effect.json").read_bytes())
            nodes = [n for n in doc["nodes"] if n["id"] in {"discharge", "camera", "ring"}]
            options = dict(style="custom", prompt="지면의 원", duration=.75, seed=42)
            with patch.dict("sys.modules", author=SimpleNamespace(generate=local_graph)):
                result = fx.generate(options, folder / "out", progress=lambda _: None)
            self.assertAlmostEqual(result["duration"], .75)
            self.assertGreater(result["coverage"], 0)
            tuned = json.loads((folder / "out/effect.json").read_bytes())
            self.assertEqual(tuned["seed"], 42)
            self.assertAlmostEqual(tuned["time_scale"], 1/.75)
            self.assertEqual(tuned["nodes"], nodes)

    def test_determinism_and_editable_controls(self):
        def render(**options):
            with tempfile.TemporaryDirectory() as temp:
                return fx.generate(options, Path(temp), progress=lambda _: None)
        slow = render(seed=0, duration=3, density=.25)
        same = render(seed=0, duration=3, density=.25)
        fast = render(seed=2**31-1, duration=.15, density=2, intensity=2, arc=220, tilt=-60)
        self.assertEqual(slow["sha256"], same["sha256"])
        self.assertEqual(slow["coverage"], same["coverage"])
        self.assertNotEqual(slow["sha256"], fast["sha256"])
        self.assertLess(slow["spawned"], fast["spawned"])
        self.assertAlmostEqual(slow["duration"], 3)
        self.assertAlmostEqual(fast["duration"], .15)


if __name__ == "__main__":
    unittest.main()
