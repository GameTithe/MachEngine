import io
import json
from pathlib import Path
import struct
import tempfile
import unittest

from PIL import Image

from pipeline import check_glb, toon_settings, views, write
from pixal import graph, EXPORT, VIEWS


class Tests(unittest.TestCase):
    def test_order(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td)/"turn.png"
            im = Image.new("RGBA", (512, 192))
            for i in range(4):
                im.paste((50*i, 50, 10, 255), (128*i+10, 10, 128*i+110, 180))
            im.save(path)
            frames, opaque = views(path)
            self.assertFalse(opaque)
            self.assertEqual([Image.open(io.BytesIO(f)).getpixel((50, 50))[0]
                              for f in frames], [0, 50, 100, 150])
            im.paste((0, 0, 0, 0), (128, 0, 256, 192))
            im.save(path)
            with self.assertRaises(ValueError):
                views(path)

    def test_sheet_divider_follows_transparent_margin(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td)/"views.png"
            im = Image.new("RGBA", (512, 192))
            for i in range(4):
                im.paste((50*i, 50, 10, 255), (128*i+20, 10, 128*i+110, 180))
            im.paste((0, 50, 10, 255), (105, 50, 135, 120))
            im.save(path)
            frames, _ = views(path)
            self.assertEqual([Image.open(io.BytesIO(f)).width for f in frames],
                             [115, 90, 90, 90])

    def test_modes(self):
        for texture in (0, 1024):
            nodes = graph(list(VIEWS), 5, 1024, texture)
            self.assertEqual(nodes[EXPORT]["class_type"], "SaveGLB")
            self.assertEqual("196" in nodes, bool(texture))
            self.assertEqual("193" in nodes, False)
            for i, name in enumerate(VIEWS):
                self.assertEqual(nodes[str(400+i)]["inputs"]["image"], name)
                self.assertEqual(nodes["324"]["inputs"][name], [str(420+i), 0])
        self.assertIn("193", graph(list(VIEWS), 5, 1024, 0, remove_background=True))
        for names, resolution in [(list(VIEWS), 512), (["a"], 1024)]:
            with self.assertRaises(ValueError):
                graph(names, 5, resolution, 0)

    def test_toon_material_indices(self):
        doc = {"meshes": [{"primitives": [{"material": 1}, {"material": 1}, {}]},
                           {"primitives": [{"material": 0}]}]}
        settings = toon_settings(doc)
        self.assertEqual([m["index"] for m in settings["materials"]], [None, 0, 1])

    def test_invalid_output(self):
        content = json.dumps({"meshes": []}).encode()
        bad = struct.pack("<4sIII4s", b"glTF", 2, 20+len(content), len(content), b"JSON")+content
        for data in [bad, bad[:-1], b""]:
            with self.assertRaises(ValueError):
                check_glb(data)

    def test_replace(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td)/"record"
            write(path, b"first")
            write(path, b"next")
            self.assertEqual(path.read_bytes(), b"next")


if __name__ == "__main__":
    unittest.main()
