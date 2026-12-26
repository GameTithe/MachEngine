import io
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image

from quality import _finish, _geometry, inspect_image, inspect_model
from quality_glb import preflight, same_bindings
import quality_review


def cube(change=None):
    """A textured 50 cm glTF cube with an explicit BIN chunk."""
    binary = bytearray()
    doc = dict(asset={"version": "2.0"}, nodes=[dict(name="Prop", mesh=0)],
               scene=0, scenes=[dict(nodes=[0])], bufferViews=[], accessors=[])

    def view(data):
        doc["bufferViews"].append(dict(buffer=0, byteOffset=len(binary), byteLength=len(data)))
        binary.extend(data)
        binary.extend(bytes(-len(binary) % 4))
        return len(doc["bufferViews"]) - 1

    def attr(kind, fmt, count, flat_values):
        data = struct.pack("<" + fmt * len(flat_values), *flat_values)
        doc["accessors"].append(dict(bufferView=view(data), count=count, type=kind,
                                     componentType=5126 if fmt == "f" else 5123))
        return len(doc["accessors"]) - 1

    corners = [(-1, 0, -1), (1, 0, -1), (1, 2, -1), (-1, 2, -1),
               (-1, 0, 1), (1, 0, 1), (1, 2, 1), (-1, 2, 1)]
    positions = attr("VEC3", "f", 8, [v * 0.25 for p in corners for v in p])
    doc["accessors"][0].update(min=[-0.25, 0, -0.25], max=[0.25, 0.5, 0.25])
    uv = attr("VEC2", "f", 8, [v for x in range(8) for v in (x / 8, (x / 8)**2)])
    triangles = [0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4,
                 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7]
    index = attr("SCALAR", "H", len(triangles), triangles)
    doc["meshes"] = [dict(name="Prop", primitives=[dict(indices=index, material=0,
                           attributes=dict(POSITION=positions, TEXCOORD_0=uv))])]
    buf = io.BytesIO()
    Image.new("RGB", (8, 8), "green").save(buf, "PNG")
    doc["images"] = [dict(bufferView=view(buf.getvalue()), mimeType="image/png")]
    doc["textures"] = [dict(source=0)]
    doc["materials"] = [dict(name="Green", pbrMetallicRoughness=dict(baseColorTexture=dict(index=0)))]
    doc["buffers"] = [dict(byteLength=len(binary))]
    if change:
        change(doc, binary)
    raw = json.dumps(doc).encode()
    raw += b" " * (-len(raw) % 4)
    header = struct.pack("<4sIII4s", b"glTF", 2, 28 + len(raw) + len(binary), len(raw), b"JSON")
    return header + raw + struct.pack("<I4s", len(binary), b"BIN\0") + binary


class AssetQualityTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.image = self.root / "테스트 & image.png"
        self.model = self.root / "asset.glb"

    def sheet(self, boxes=None):
        pic = Image.new("RGBA", (512, 208))
        for x, y, r, b in boxes or [(128*i+9, 6, 128*i+113, 202) for i in range(4)]:
            pic.paste("blue", (x, y, r, b))
        pic.save(self.image)
        return inspect_image(self.image, "character", turnaround=True)

    def test_valid_empty_opaque_cropped_and_misaligned(self):
        good = self.sheet()
        self.assertEqual(good["status"], "approved")
        self.assertEqual(good["metrics"]["alignment_error"], 0)
        self.assertEqual(good["visual"]["status"], "skipped")
        boxes = good["metrics"]["views"]
        missing = self.sheet(boxes[:3])
        self.assertTrue(missing["critical"])
        self.assertEqual(missing["issues"][0]["action"], "regenerate_sheet")
        drift = self.sheet([[9, 100, 113, 202], *boxes[1:]])
        self.assertEqual(drift["issues"][0]["code"], "alignment")
        self.assertFalse(drift["eligible"])
        self.assertTrue(self.sheet([[0, 6, 113, 202], *boxes[1:]])["critical"])
        self.assertTrue(self.sheet([[9, 6, 240, 202], *boxes[2:]])["critical"])
        Image.new("RGB", (512, 208), "white").save(self.image)
        self.assertEqual(inspect_image(self.image, "prop")["status"], "usable")
        self.assertTrue(inspect_image(self.image, "prop", turnaround=True)["critical"])
        with patch("quality_review.review") as remote:
            for content in [b"image", None]:
                if content:
                    self.image.write_bytes(content)
                else:
                    Image.new("RGBA", (512, 208)).save(self.image)
                result = inspect_image(self.image, "prop", visual=True)
                self.assertTrue(result["critical"])
                self.assertFalse(result["eligible"])
                self.assertEqual(result["visual"]["status"], "skipped")
            remote.assert_not_called()

    def test_visual_thresholds_and_fail_closed(self):
        self.sheet()
        with patch("quality_review.review") as remote:
            for score, status in [(90, "approved"), (80, "usable"), (65, "repair"), (64, "regenerate")]:
                remote.return_value = dict.fromkeys(quality_review.AXES, score) | {"issues": []}
                result = inspect_image(self.image, "character", visual=True, turnaround=True)
                self.assertEqual(result["status"], status)
                self.assertEqual(result["visual"]["identity"], score)
            remote.return_value = dict.fromkeys(quality_review.AXES, 99) | {"issues": [
                dict(severity="critical", part="hands", problem="양손에 도구가 있습니다.")]}
            result = inspect_image(self.image, "character", visual=True)
            self.assertEqual(result["issues"][0]["action"], "revise_image")
            self.assertFalse(result["eligible"])
            remote.side_effect = subprocess.TimeoutExpired("codex", 1)
            failed = inspect_image(self.image, "character", visual=True)
            self.assertEqual(failed["visual"]["status"], "unavailable")
            self.assertEqual(failed["issues"][0]["action"], "review")
            self.assertFalse(failed["eligible"])

    def test_codex_login_only_staged_paths_and_schema(self):
        self.sheet()
        (self.root / ("codex.exe" if os.name == "nt" else "codex")).touch()
        reply = dict.fromkeys(quality_review.AXES, 91) | {"issues": []}

        def run(cmd, **opts):
            self.assertNotIn("OPENAI_API_KEY", opts["env"])
            if cmd[1] == "login":
                return subprocess.CompletedProcess(cmd, 0, b"", b"Logged in using ChatGPT")
            self.assertEqual(cmd.count("--image"), 7)
            self.assertNotIn(str(self.image), cmd)
            self.assertIn("read-only", cmd)
            tmp = Path(opts["cwd"])
            self.assertEqual(len(list(tmp.glob("view-*.png"))), 7)
            self.assertIn("expected style", opts["input"].decode())
            self.assertIn("pastel", opts["input"].decode())
            self.assertNotIn("private", opts["input"].decode())
            self.assertEqual(json.loads((tmp/"schema.json").read_bytes()), quality_review.SCHEMA)
            (tmp/"review.json").write_text(json.dumps(reply))
            return subprocess.CompletedProcess(cmd, 0, b"", b"")

        with patch.dict(os.environ, PATH=str(self.root), OPENAI_API_KEY="unused"):
            with patch("quality_review.subprocess.run", run):
                style = dict(palette="pastel", images=["private.png"], proportions="private")
                result = quality_review.review([self.image]*6, "weapon", "model", self.image, "expected style",
                                               style=style)
                self.assertEqual(result, reply)
            with patch("quality_review.subprocess.run") as mocked:
                mocked.return_value = subprocess.CompletedProcess([], 0, b"", b"Logged in using an API key")
                with self.assertRaises(RuntimeError):
                    quality_review.review([self.image], "weapon", "image", None, "")
                self.assertEqual(mocked.call_count, 1)
        for invalid in [dict(identity=True), dict(texture=-1), dict(extra="x"), dict(issues=[{}])]:
            with self.assertRaises(ValueError):
                quality_review._validate({**reply, **invalid})

    def test_quality_gates_do_not_average_away_critical_defects(self):
        mesh = dict(triangles=100, area=0.6, degenerate=0, inverted=False, inconsistent_edges=0,
                    detached=0, multi_edges=0, edges=120, boundary_edges=15)
        metrics = dict(dimensions=[1, 0.6, 1.8], pivot=[0, 0, 0], untextured=0, triangles=100,
                       invalid_normal_meshes=[], unreferenced_vertices=0, meshes={"Head": mesh},
                       seams={"Upper/Head": 42})

        def model():
            return _finish(_geometry("character", metrics, 100), [], None, True, "test", None)

        with patch("quality_review.review") as remote:
            remote.return_value = dict.fromkeys(quality_review.AXES, 82) | {"issues": []}
            result = model()
            self.assertEqual((result["local_score"], result["score"]), (96, 82))
            self.assertTrue(result["eligible"])
            remote.return_value = dict.fromkeys(quality_review.AXES, 99) | {"issues": [
                dict(part="hands", severity="critical", problem="손이 분리되었습니다.")]}
            blocked = model()
            self.assertFalse(blocked["eligible"])
            self.assertEqual(blocked["status"], "blocked")
            self.assertEqual(blocked["issues"][0]["part"], "hands")
            self.assertEqual(blocked["issues"][0]["action"], "regenerate_part")
            remote.reset_mock()
            metrics["seams"]["Upper/Head"] = 0
            missing = model()
            self.assertTrue(missing["critical"])
            self.assertEqual(missing["issues"][0]["code"], "seam")
            remote.assert_not_called()
            # A repeated vertex index can vanish on import, leaving a plausible open surface.
            metrics.update(seams={}, triangles=101)
            lost = model()
            self.assertEqual(lost["issues"][0]["code"], "triangle_mismatch")
            self.assertFalse(lost["eligible"])
            remote.assert_not_called()
            metrics.update(seams={}, triangles=220)
            mesh.update(detached=1, collapsed_uv=10, inconsistent_edges=12)
            issues = {i["code"] for i in model()["issues"]}
            self.assertTrue({"triangle_budget", "detached", "uv_collapsed", "winding"} <= issues)

    def test_rejects_external_references_and_lossy_repair(self):
        with patch("quality_review.Image.open") as opened:
            for external in ["https://example.invalid/a.png", "//server/share/ref.png"]:
                with self.assertRaises(ValueError):
                    quality_review.read_image(external)
            opened.assert_not_called()
        self.assertTrue(same_bindings(cube(), cube()))
        self.assertFalse(same_bindings(cube(), cube(lambda d, b: d["materials"][0].update(alphaMode="BLEND"))))
        self.assertFalse(same_bindings(cube(lambda d, b: d.update(animations=[{}])), cube()))

    def inspect(self, **options):
        return inspect_model(self.model, "prop", workdir=self.root, blender=os.getenv("BLENDER"), **options)

    def test_invalid_glb_stops_before_blender_and_ai(self):
        self.assertEqual(preflight(cube())["triangles"], 12)
        bad = [b"", cube()[:-1], cube(lambda d, b: d["buffers"][0].update(uri="../unsafe.bin")),
               cube(lambda d, b: d["images"][0].update(uri="http://example.invalid/a.png")),
               cube(lambda d, b: d["textures"][0].update(source=7)),
               cube(lambda d, b: d["nodes"][0].update(children=[0])),
               cube(lambda d, b: d["scenes"][0].update(nodes=[])),
               cube(lambda d, b: d["meshes"][0]["primitives"][0]["attributes"].pop("TEXCOORD_0")),
               cube(lambda d, b: d["images"][0].update(mimeType="image/jpeg")),
               cube(lambda d, b: d["materials"][0].update(alphaMode="MASK", alphaCutoff=1.1)),
               cube(lambda d, b: d["accessors"][0].update(count=50)),
               cube(lambda d, b: struct.pack_into("<f", b, 0, float("nan"))),
               cube(lambda d, b: struct.pack_into("<H", b, d["bufferViews"][2]["byteOffset"], 42))]
        with patch("quality._run_blender") as blender, patch("quality_review.review") as visual:
            for data in bad:
                self.model.write_bytes(data)
                result = self.inspect(visual=True)
                self.assertTrue(result["critical"])
                self.assertFalse(result["eligible"])
                self.assertEqual(self.model.read_bytes(), data)
            blender.assert_not_called()
            visual.assert_not_called()

    @unittest.skipUnless(os.getenv("BLENDER"), "Set BLENDER for real six-view audit and recovery")
    def test_blender_repair_revalidated_preserves_source(self):
        def damage(doc, data):
            doc["nodes"][0].update(scale=[2, 2, 2], translation=[2, 1, 0])
            offset = doc["bufferViews"][2]["byteOffset"]
            values = struct.unpack_from("<36H", data, offset)
            struct.pack_into("<36H", data, offset, *reversed(values))

        original = cube(damage)
        self.model.write_bytes(original)
        result = self.inspect()
        self.assertEqual(self.model.read_bytes(), original)
        self.assertIn("scale_and_pivot", result["repairs"], result)
        self.assertIn("Prop:inverted_winding", result["repairs"])
        self.assertNotEqual(Path(result["model_path"]), self.model)
        self.assertGreater(result["score"], result["before"]["score"])
        self.assertTrue(result["eligible"])
        self.assertEqual(result["metrics"]["triangles"], 12)
        self.assertEqual(result["metrics"]["textures"], 1)
        self.assertEqual(len(result["renders"]), 6)
        for path in result["renders"]:
            with Image.open(path) as pic:
                self.assertEqual(pic.size, (384, 384))
                low, high = pic.convert("L").getextrema()
                self.assertGreater(high-low, 5)
