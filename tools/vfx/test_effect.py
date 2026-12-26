import copy
from pathlib import Path
import tempfile
import unittest

from PIL import Image

import effect
from registry import encoded, parse


class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.doc = {"name": "Review", "schema_version": "0.1.0", "duration": 1,
                    "layers": [{"id": "main"}, {"id": "tail"}], "seed": 12,
                    "nodes": [{"id": "ring", "type": "mesh", "layer": "main",
                               "inputs": {"material": "glow.out"}},
                              {"id": "glow", "type": "material"},
                              {"id": "line", "type": "beam", "layer": "tail"}],
                    "controls": [{"id": "beam", "bindings": [{"node": "line", "parameter": "width"}]}]}

    def test_frame_in_progress_not_counted(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "frame_0001.png"
            self.assertFalse(effect.complete_png(path))
            path.touch()
            self.assertFalse(effect.complete_png(path))
            Image.new("RGB", (32, 32)).save(path)
            self.assertTrue(effect.complete_png(path))
            path.write_bytes(path.read_bytes()[:-1])
            self.assertFalse(effect.complete_png(path))

    def test_resources_and_dependencies(self):
        effect.profile(self.doc)
        for kind, params in [
                ("texture", {"width": 1000, "height": 2000, "frames": 3}),
                ("texture", {"width": 1025, "frames": 8}),
                ("texture", {"source": "file"}),
                ("mesh", {"path": "unapproved.obj"}), ("mesh", {"segments": 65}),
                ("particle_system", {"max_particles": 65537})]:
            with self.subTest(kind=kind, params=params), self.assertRaises(ValueError):
                effect.profile(dict(self.doc, nodes=[dict(id="x", type=kind, parameters=params)]))
        self.doc["controls"][0]["bindings"][0] = {"node": "ring", "parameter": "variants"}
        with self.assertRaises(ValueError):
            effect.profile(self.doc)
        for key, value in [("duration", 0), ("duration", 121), ("nodes", []), ("nodes", [None]),
                           ("controls", [None]), ("controls", [{"id": "x", "bindings": [{}]}])]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                effect.profile(dict(self.doc, **{key: value}))

    def test_layer_lock_includes_shared_material(self):
        pins = effect.locked_data(self.doc, ["main"])
        updated = parse(effect.edit(encoded(self.doc), controls={"beam": 1.5}, layers={"tail": False}))
        self.assertEqual(pins, effect.locked_data(updated, ["main"]))
        for index in (0, 1):
            changed = copy.deepcopy(updated)
            changed["nodes"][index]["parameters"] = {"x": 42}
            self.assertNotEqual(pins, effect.locked_data(changed, ["main"]))
        updated["controls"][0]["bindings"] = [{"node": "glow", "parameter": "intensity"}]
        self.assertNotEqual(pins, effect.locked_data(updated, ["main"]))
        for kw in [dict(seed=-1), dict(speed=9), dict(controls={"not_found": 2}), dict(layers={"tail": 2})]:
            with self.subTest(kw=kw), self.assertRaises(ValueError):
                effect.edit(encoded(self.doc), **kw)


@unittest.skipUnless(effect.BINARY.is_file(), "AetherFX 설치가 필요합니다.")
class RenderTests(unittest.TestCase):
    def test_official_examples_fit_profile(self):
        self.assertIn("fire_aoe", effect.examples())
        self.assertNotIn("meteor", effect.examples())
        for name in effect.examples():
            with self.subTest(name=name):
                effect.profile(parse(effect.example(name)))
        with self.assertRaises(ValueError):
            effect.example("../community")

    def test_real_review_and_branches(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp) / "테스트 작업"
            source = effect.example("sword_strike")
            events = []
            report = lambda *args: events.append(args)
            review = effect.draft(work, source, progress=report)
            key = review["revision"]
            self.assertEqual(review["count"], 31)
            self.assertEqual(len(events[0]), 1)
            values = [done for stage, done, total in events[1:]]
            self.assertEqual({event[2] for event in events[1:]}, {38})
            self.assertEqual(values, sorted(values))
            self.assertEqual(values[0], 0)
            self.assertIn(31, values)
            self.assertEqual(values[-1], 38)
            self.assertGreater(review["coverage"], 0)
            self.assertEqual(len(list((work / key / "angles").glob("frame_*.png"))), 6)
            second = effect.edit(source, controls={"global_speed": 2, "hue": 130})
            events.clear()
            with self.assertRaisesRegex(ValueError, "잠긴"):
                effect.draft(work, second, parent=key, locked=["impact"], progress=report)
            self.assertEqual([len(event) for event in events], [1])
            self.assertEqual(len(list(work.iterdir())), 1)
            updated = effect.draft(work, second, parent=key)
            self.assertEqual(updated["parent"], key)
            self.assertEqual(updated["wall_duration"], 0.25)
            self.assertEqual(effect.revision(work, key)[1], source)
            (work / key / "effect.json").write_bytes(second)
            with self.assertRaisesRegex(ValueError, "변경"):
                effect.revision(work, key)
            with self.assertRaises(ValueError):
                effect.revision(work, "../" + key)


if __name__ == "__main__":
    unittest.main()
