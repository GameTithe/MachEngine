"""Opt in with BLENDER set to a Blender 5.3 executable."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from PIL import Image

from pipeline import check_glb, verify_export


@unittest.skipUnless(os.getenv("BLENDER"), "Requires BLENDER for mesh export")
class BlenderFinishTests(unittest.TestCase):
    def finish(self, extents, *args):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "box.obj"
            preview = src.with_suffix(".png")
            dest = src.with_suffix(".glb")
            # Off-center input makes both horizontal and vertical pivot errors visible.
            corners = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0),
                       (0, 0, 1), (1, 0, 1), (1, 1, 1), (0, 1, 1)]
            points = ["v " + " ".join(str(3 + a * b) for a, b in zip(corner, extents))
                      for corner in corners]
            src.write_text("\n".join(points + ["f 4 3 2 1", "f 5 6 7 8", "f 1 2 6 5",
                                              "f 2 3 7 6", "f 3 4 8 7", "f 4 1 5 8"]))
            result = subprocess.run(
                [os.environ["BLENDER"], "-b", "--factory-startup", "--disable-autoexec",
                 "-t", "4", "--python-exit-code", "1", "-P", Path(__file__).with_name("blender_finish.py"),
                 "--", "--input", src, "--output", dest, "--preview", preview, *args],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            self.assertEqual(result.returncode, 0, result.stdout[-1500:])
            with Image.open(preview) as image:
                self.assertEqual(image.size, (768, 768))
                image.verify()
            return check_glb(dest.read_bytes())

    def test_static(self):
        for name, extents, size in [("Vehicle", (12, 2, 3), 4.2), ("Weapon", (1, 10, 2), 0.5)]:
            with self.subTest(name=name):
                doc = self.finish(extents, "--static-name", name, "--static-size", str(size))
                self.assertEqual(verify_export(doc, False), 12)
                self.assertNotIn("skins", doc)
                self.assertEqual([n["name"] for n in doc["nodes"]], [name])
                primitive = doc["meshes"][0]["primitives"][0]
                self.assertNotIn("WEIGHTS_0", primitive["attributes"])
                bounds = doc["accessors"][primitive["attributes"]["POSITION"]]
                for axis, length in enumerate(extents):
                    expected = length * size / max(extents)
                    low = 0 if axis == 1 else -expected / 2
                    self.assertAlmostEqual(bounds["min"][axis], low, places=5)
                    self.assertAlmostEqual(bounds["max"][axis], low + expected, places=5)

    def test_rigged_character(self):
        doc = self.finish((1, 3, 1), "--rig")
        self.assertEqual(verify_export(doc, True), 12)
