import json
import math
import os
from pathlib import Path
import struct
import tempfile
import unittest

if __package__:
    from . import model
else:
    import model


SWORD = dict(method="blender", shape="sword", category="weapon", prompt="금빛 가드에 청록색 수정 한손검")
PART = dict(kind="torus", center=[.6, 0, .25], size=[.7, .7, .05], rotation=[90, 0, 0],
            mirror=True, material="secondary")
KIT = dict(method="kit", shape=None, category="prop", prompt="청동 고리 두 개", parts=[PART])


class ModelContract(unittest.TestCase):
    def test_turnaround_preserves_category_instructions_with_clear_boundaries(self):
        prompt = model._turnaround("A-pose. Empty hands. Landscape 2:1.")
        for part in ("Empty hands", "A-pose", "3:1", "25%", "50%", "75%", "80%"):
            self.assertIn(part, prompt)
        self.assertNotIn("2:1", prompt)

    def test_default_and_edited_recipe(self):
        original = SWORD.copy()
        normalized = model.validate(SWORD)
        self.assertEqual(original, SWORD)
        self.assertEqual(normalized["size"], 1)
        self.assertEqual(normalized, model.validate(normalized))
        edit = model.validate(dict(SWORD, size=1.3, seed=0, detail="simple", primary="#ff4d91"))
        self.assertEqual((edit["primary"], edit["size"]), ("#FF4D91", 1.3))

    def test_wrong_input_rejected_before_any_work(self):
        for field, value in (
                ("shape", "__init__"), ("category", "character"), ("category", []),
                ("shape", "../sword"), ("shape", {}), ("shape", "chest"), ("size", True),
                ("size", -1), ("size", 8.1), ("size", math.nan), ("size", math.inf),
                ("detail", "high"), ("seed", True), ("seed", 2**31), ("seed", 1.2),
                ("primary", "red"), ("secondary", "#112233\n"), ("accent", 0),
                ("prompt", "\n"), ("prompt", "a\x00b"), ("prompt", "검"*1601),
                ("method", "shell"), ("command", "calc"), ("reference", "D:/private.png"),
                ("blender", "D:/user.cmd"), ("output", "../../")):
            with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                model.validate(dict(SWORD, **{field: value}))

    def test_pixal_uses_only_requested_palette_and_fixed_humanoid(self):
        for category in model.SIZES:
            spec = dict(method="pixal", category=category, prompt="스타일화된 메탈릭 블루")
            recipe = model.validate(spec)
            self.assertFalse(recipe.keys() & model.PALETTE.keys())
            self.assertEqual(recipe["size"], model.SIZES[category])
            with self.assertRaises(ValueError):
                model.validate(dict(spec, shape="sword"))
        with self.assertRaises(ValueError):
            model.validate(dict(method="pixal", prompt="기사", category="character", size=3.0))

    def test_kit_bounded_assembly(self):
        for kind in model.PART_KINDS:
            recipe = model.validate(dict(KIT, parts=[dict(PART, kind=kind)]))
            self.assertEqual(recipe["parts"][0]["kind"], kind)
            self.assertEqual(recipe, model.validate(recipe))
        for edit in ({"parts": []}, {"parts": [PART]*33}, {"parts": [None]}, {"shape": "potion"},
                     {"category": "character"}, {"method": "pixal"}, {"category": "creature"}):
            with self.subTest(edit=edit), self.assertRaises(ValueError):
                model.validate(dict(KIT, **edit))
        for edit in ({"material": "#ffffff"}, {"kind": "python"}, {"reference": "file.png"}, {"mirror": 1},
                     {"rotation": [1, 1, 361]}, {"rotation": [True, 0, 0]}, {"center": [4.1, 0, 0]},
                     {"center": [0, 0, 0]}, {"size": [1, 0, 1]}, {"size": [math.inf, 1, 1]},
                     {"size": [1, 1]}, {"size": [1, 1, math.nan]}):
            with self.subTest(edit=edit), self.assertRaises(ValueError):
                model.validate(dict(KIT, parts=[dict(PART, **edit)]))

    def test_only_failed_fragmented_static_mesh_can_be_rebuilt(self):
        report = dict(category="prop", eligible=False, critical=False, issues=[{"code": "detached"}])
        self.assertTrue(model._can_rebuild(report))
        for edit in ({"category": "character"}, {"eligible": True}, {"critical": True},
                     {"issues": [{"code": "scale"}]}):
            self.assertFalse(model._can_rebuild(dict(report, **edit)))

    def test_wait_signal_filters_subprocess_noise(self):
        events = []
        notices = model._SlotMessages(events.append)
        notices.write("C:/private/tool.log")
        notices.write(model.WAITING)
        self.assertEqual(events, [model.WAITING])

    def test_cannot_overwrite_previous_attempt(self):
        with tempfile.TemporaryDirectory() as tmp:
            old = Path(tmp) / "model.glb"
            old.write_bytes(b"previous")
            with self.assertRaises(FileExistsError):
                model.generate(SWORD, Path(tmp))
            self.assertEqual(old.read_bytes(), b"previous")


@unittest.skipUnless(os.getenv("MACH_TEST_BLENDER") == "1", "Requires a local Blender installation")
class RealBlender(unittest.TestCase):
    def test_all_shapes_are_scaled_color_meshes_with_correct_origin(self):
        for index, (shape, category) in enumerate(model.SHAPES.items()):
            with self.subTest(shape=shape), tempfile.TemporaryDirectory() as tmp:
                folder = Path(tmp)
                recipe = dict(SWORD, shape=shape, category=category, size=.73, seed=index)
                events = []
                info = model.generate(recipe, folder, progress=events.append)
                self.assertGreaterEqual(len(events), 2)
                self.assertTrue((folder / "model.blend").stat().st_size)
                data = (folder / "model.glb").read_bytes()
                self.assertEqual(info["bytes"], len(data))
                self.assertGreater(info["triangles"], 100)
                self.assertAlmostEqual(max(info["dimensions"]), .73, places=5)
                doc = json.loads(data[20:20+struct.unpack_from("<I", data, 12)[0]])
                self.assertEqual(len(doc["meshes"]), 1)
                primitives = doc["meshes"][0]["primitives"]
                self.assertLessEqual(len(primitives), 3)
                self.assertTrue(all("COLOR_0" in p["attributes"] for p in primitives))
                bounds = [doc["accessors"][p["attributes"]["POSITION"]] for p in primitives]
                lo, hi = min(a["min"][1] for a in bounds), max(a["max"][1] for a in bounds)
                if category == "weapon":
                    self.assertLess(lo, 0)
                    self.assertGreater(hi, 0)
                    self.assertEqual(info["origin"], "grip")
                else:
                    self.assertAlmostEqual(lo, 0, places=5)
                    self.assertEqual(info["origin"], "base")

    def test_bounded_kit_and_seed_repeatability(self):
        with tempfile.TemporaryDirectory() as tmp:
            seed_meshes = []
            for i, seed in enumerate((42, 42, 43)):
                folder = Path(tmp) / str(i)
                folder.mkdir()
                parts = [dict(PART, center=[.6, 0, -.93+.06*j],
                              kind=model.PART_KINDS[j] if j < len(model.PART_KINDS) else "torus")
                         for j in range(32)]
                info = model.generate(dict(KIT, parts=parts, seed=seed), folder, progress=lambda text: None)
                self.assertEqual(info["parts"], 64)
                self.assertLessEqual(info["triangles"], 16000)
                seed_meshes.append((folder / "model.glb").read_bytes())
            self.assertEqual(seed_meshes[0], seed_meshes[1])
            self.assertNotEqual(seed_meshes[0], seed_meshes[2])


if __name__ == "__main__":
    unittest.main()
