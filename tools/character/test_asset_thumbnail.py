"""AssetDB rest-pose and texture thumbnail regression tests."""
from copy import deepcopy
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from uuid import uuid4

from PIL import Image

from asset_library import Library, digest, save_json
import asset_thumbnail as thumb


def translation(x=0, y=0, z=0):
    return [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [x, y, z, 1]]


def panel(material=0):
    # Facing Mach +X with distinct UV1 quadrants. UV0 deliberately points elsewhere.
    vertices = [dict(position=[0, y, z], normal=[1, 0, 0], uv={"0": [0, 0], "1": [(1-y)/2, 1-z/4]})
                for y, z in [(1, 0), (-1, 0), (-1, 4), (1, 4)]]
    return dict(material=material, indices=[0, 1, 2, 0, 2, 3], vertices=vertices)


def material(rgb, mode="OPAQUE"):
    return dict(common=dict(base_color=rgb, alpha=dict(mode=mode, cutoff=0.5), textures={}))


def fixture():
    binding = dict(texture=0, uv=1, sampler=dict(mag_filter=9728, wrap_s=33071, wrap_t=33071))
    painted = material([1, 1, 1, 1])
    painted["common"]["textures"]["base_color"] = binding
    texture = dict(format="rgba8", transfer="srgb_rgb_linear_alpha",
                   mips=[dict(offset=4, width=2, height=2, size=16)])
    return dict(nodes=[dict(mesh=0, local=translation()), dict(mesh=1, local=translation(y=50))],
                default_scene=1, scenes=[dict(roots=[1]), dict(roots=[0])],
                meshes=[dict(primitives=[panel()]), dict(primitives=[panel(), panel()])],
                skins=[], textures=[texture], materials=[painted])


class ThumbnailTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.project = Path(temp.name).resolve()
        save_json(self.project / "project.maha.json", {"project_id": str(uuid4())})
        self.library = Library(self.project)
        self.source = self.project / "model.glb"
        self.source.write_bytes(b"immutable source")
        self.record = {"key": "c"*64}
        root = self.library.file(".maha/assets/objects/" + self.record["key"])
        self.meta = root / "asset.json"
        self.pixels = root / "textures.rgba"
        self.doc = fixture()
        self.doc["inputs"] = {"source_sha256": digest(self.source)}
        save_json(self.meta, self.doc)
        self.pixels.write_bytes(b"mips" + bytes.fromhex("ff0000ff 00ff00ff 0000ffff ffff00ff"))
        self.record.update(asset_sha256=digest(self.meta), pixels_sha256=digest(self.pixels))

    def info(self):
        return thumb.import_info(self.library, self.record, self.source)

    def test_missing_numpy_and_bad_digest_are_per_record_errors(self):
        with patch.object(thumb, "np", None):
            with self.assertRaisesRegex(ValueError, "NumPy"):
                self.info()
        self.pixels.write_bytes(b"truncated")
        with self.assertRaisesRegex(ValueError, "캐시"):
            self.info()
        self.assertEqual(self.source.read_bytes(), b"immutable source")
        self.assertFalse(self.library.store("thumbs").exists())

    def test_sync_skips_bad_records_and_retains_cache_without_numpy(self):
        good, bad = str(uuid4()), str(uuid4())
        for asset in (good, bad):
            record = dict(self.record, asset_id=asset, source=self.source.name, status="ready")
            if asset == bad:
                record["pixels_sha256"] = "0"*64
            save_json(self.library.file(".maha/assets/records/" + asset + ".json"), record)
        with patch.object(thumb, "np", None):
            self.library.sync()
            self.assertIn("NumPy", self.library.read()["error"])
            target = self.library.store("thumbs/" + self.record["key"] + ".v2.png")
            target.parent.mkdir(parents=True, exist_ok=True)
            Image.new("RGBA", (256, 256), "blue").save(target)
            self.library.sync()
        state = self.library.read()
        self.assertIn(bad, state["error"])
        self.assertEqual(len(state["assets"]), 1)
        self.assertEqual(state["assets"][0]["versions"][0]["asset_id"], good)

    @unittest.skipIf(thumb.np is None, "Requires client NumPy")
    def test_active_scene_z_up_uv1_and_cache(self):
        info = self.info()
        self.assertEqual((info["texture"], info["triangles"], info["rig"]), (2, 2, False))
        target = self.library.file(info["thumbnail"])
        self.assertEqual(target.name, "c"*64 + ".v2.png")
        with Image.open(target) as pic:
            self.assertEqual(pic.size, (256, 256))
            l, t, r, b = pic.getbbox()
            self.assertGreater(b-t, 1.8*(r-l))
            for pt, color in [((102, 72), (1, 0, 0)), ((154, 72), (0, 1, 0)),
                              ((102, 184), (0, 0, 1)), ((154, 184), (1, 1, 0))]:
                rgba = pic.getpixel(pt)
                self.assertEqual(tuple(int(c > 160) for c in rgba), (*color, 1))
        self.assertEqual(digest(self.source), self.doc["inputs"]["source_sha256"])
        with patch.object(thumb, "np", None):
            self.assertEqual(self.info(), info)
        target.write_bytes(b"corrupt")
        self.assertEqual(self.info(), info)
        with Image.open(target) as pic:
            pic.verify()

    @unittest.skipIf(thumb.np is None, "Requires client NumPy")
    def test_depth_mask_and_vertex_color(self):
        doc = fixture()
        doc["scenes"][1]["roots"].append(1)
        doc["nodes"][1]["local"] = translation(x=0.1)
        doc["materials"] = [material([1, 0, 0, 1]), material([1, 1, 1, 1])]
        front = panel(1)
        for vertex in front["vertices"]:
            vertex["color"] = [0, 1, 0, 1]
        doc["meshes"][1]["primitives"] = [front]

        def center():
            visible, parts, _ = thumb._parts(doc)
            png = thumb._draw(doc, io.BytesIO(), visible, parts)
            with Image.open(io.BytesIO(png)) as pic:
                return pic.getpixel((128, 128))

        for order in ([0, 1], [1, 0]):
            doc["scenes"][1]["roots"] = order
            self.assertGreater(center()[1], 200)
        doc["materials"][1] = material([1, 1, 1, 0], "MASK")
        self.assertGreater(center()[0], 200)

    @unittest.skipIf(thumb.np is None, "Requires client NumPy")
    def test_rest_skin_uses_joint_palette_instead_of_mesh_transform(self):
        np = thumb.np
        world = np.array(translation(x=50))
        prim = {"skin": dict(joints=[[0, 1, 0, 0]], weights=[[0.25, 0.75, 0, 0]])}
        skin = dict(joints=[2, 3], inverse_bind=[translation(x=-1), translation(z=-4)])
        worlds = {2: translation(x=5), 3: translation(z=6)}
        np.testing.assert_allclose(thumb._matrices(1, world, prim, skin, worlds)[0], translation(x=1, z=1.5))
        np.testing.assert_allclose(thumb._matrices(1, world, prim, None, {})[0], world)

    @unittest.skipIf(thumb.np is None, "Requires client NumPy")
    def test_child_translation_follows_parent_rotation(self):
        doc = fixture()
        root = doc["nodes"][0]["local"]
        root[0][:2], root[1][:2] = [0, 1], [-1, 0]
        doc["nodes"].append(dict(mesh=0, local=translation(x=2), parent=0))
        visible, parts, _ = thumb._parts(doc)
        parent, child = thumb._geometry(doc, visible, parts)
        delta = (child[0] - parent[0]).mean(axis=0)
        # +X rotated into +Y should move the child left more than it moves in depth.
        self.assertLess(delta[0], -abs(delta[2]))

    @unittest.skipIf(thumb.np is None, "Requires client NumPy")
    def test_malformed_inputs_cannot_escape_cpu_bounds(self):
        del self.record["asset_sha256"]
        bad = [lambda d: d["scenes"][1].update(roots=[0, 0]),
               lambda d: d["nodes"][0].update(parent=0),
               lambda d: d["nodes"][0].update(mesh=-1),
               lambda d: d["meshes"][0]["primitives"][0].update(indices=[0, 1, 99]),
               lambda d: d["textures"][0]["mips"][0].update(offset=99),
               lambda d: d["textures"][0]["mips"][0].update(width=2**51),
               lambda d: d["nodes"][0].update(local=[])]
        for damage in bad:
            doc = deepcopy(self.doc)
            damage(doc)
            save_json(self.meta, doc)
            with self.assertRaises((IndexError, ValueError)):
                self.info()
        save_json(self.meta, self.doc)
        with patch.object(thumb, "MAX_FRAGMENTS", 8), self.assertRaisesRegex(ValueError, "겹치는 면"):
            self.info()
