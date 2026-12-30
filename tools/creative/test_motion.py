"""Run with python -m unittest tools.creative.test_motion; set BLENDER for real GLB tests."""

import copy
import json
import math
import os
import struct
import tempfile
import unittest
from pathlib import Path

from tools.creative import motion


def take():
    """An original three-pose reach in the same coordinates as MotionLab's export."""
    points = {"pelvis": [0, 0, 0.97], "spine": [0, 0, 1.105], "neck": [0, 0, 1.49], "head": [0, 0, 1.78]}
    for side, d in (("l", 1), ("r", -1)):
        for joint, x, y, z in (
            ("shoulder", 0.188, 0, 1.437),
            ("elbow", 0.403, 0, 1.209),
            ("wrist", 0.587, 0, 1.015),
            ("hand", 0.695, 0, 0.894),
            ("hip", 0.097, 0, 0.942),
            ("knee", 0.106, 0, 0.507),
            ("ankle", 0.108, 0, 0.085),
            ("toe", 0.108, -0.172, 0.046),
        ):
            points[side + "_" + joint] = [x * d, y, z]
    reach = dict(points, r_elbow=[-0.205, -0.24, 1.24], r_wrist=[-0.18, -0.50, 1.27])
    return {
        "names": list(points),
        "joints": [list(row.values()) for row in (points, reach, points)],
        "contacts": [[1, 1]] * 3,
        "fps": 6,
        "events": {"impact": 1},
        "note": "not part of the take",
    }


class ControlsTest(unittest.TestCase):
    def test_controls_are_data_only(self):
        defaults = motion.validate({})
        self.assertEqual(motion.validate(defaults), defaults)
        self.assertEqual(defaults["style"], "sword")
        for spec in (
            {"path": "x"},
            {"script": "x"},
            {"_source": "file.glb"},
            {"_slot": "walk"},
            {"_take": "file.json", "_slot": "idle"},
            {"style": "other"},
            {"weight": False},
            {"cadence": 1.401},
            {"breath": float("nan")},
            {"reach": float("inf")},
            {"_palette": {"primary": "red"}},
            {"_palette": {"camera": "#abc012"}},
        ):
            with self.subTest(spec=spec), self.assertRaises(ValueError):
                motion.validate(spec)

    def test_key_edits(self):
        edit = {
            "clip": "attack",
            "channel": "r_wrist",
            "at": 8 / 22,
            "radius": 0.14,
            "offset": [0, 0, 0.07],
        }
        copy_edit = motion.validate({"edits": [edit]})["edits"][0]
        copy_edit["offset"][0] = 1
        self.assertEqual(edit["offset"][0], 0)
        for invalid in (
            dict(edit, radius=0),
            dict(edit, channel="source"),
            dict(edit, clip="curl"),
            dict(edit, offset=[0, True, 0]),
            dict(edit, at=2),
            dict(edit, offset=[0, 0, 0.13]),
        ):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                motion.validate({"edits": [invalid]})

    def test_capture_schema(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "input.pose.json"
            data = take()
            path.write_text(json.dumps(data))
            self.assertEqual(set(motion.read_take(path)), {"names", "joints", "contacts", "fps", "events"})
            for update in (
                {"fps": False},
                {"fps": 121},
                {"events": {"impact": 3}},
                {"contacts": [[1, 1]]},
                {"contacts": [[0, 1.1]] * 3},
                {"joints": data["joints"][:2]},
                {"joints": data["joints"] * 301},
                {"joints": data["joints"] * 31},
                {"names": data["names"][:-1] + [data["names"][0]]},
                {"joints": [[[0, 0, 0]] * 20] * 3},
            ):
                path.write_text(json.dumps({**data, **update}))
                with self.assertRaises(ValueError):
                    motion.read_take(path)
            invalid = copy.deepcopy(data)
            invalid["joints"][1][0][2] = float("inf")
            path.write_text(json.dumps(invalid))
            with self.assertRaises(ValueError):
                motion.read_take(path)
            for marker in ("r_toe", "l_hand", "r_shoulder", "l_hip"):
                dislocated = copy.deepcopy(data)
                dislocated["joints"][1][data["names"].index(marker)] = [15, 1, 0]
                path.write_text(json.dumps(dislocated))
                with self.assertRaises(ValueError):
                    motion.read_take(path)
            path.write_bytes(b" " * (motion.TAKE_MAX_BYTES + 1))
            with self.assertRaises(ValueError):
                motion.read_take(path)

    def test_timing_and_loop(self):
        try:
            from tools.creative.motion_lib import controls
        except ModuleNotFoundError as exc:
            if exc.name == "numpy":
                self.skipTest("Install tools/character/requirements.txt for numerical tests")
            raise
        for style in ("sword", "punch"):
            for index in (0, 1, 2):
                p = motion.validate({"style": style, **{k: v[index] for k, v in motion.CONTROLS.items()}})
                for clip in motion.CLIPS:
                    frames, loop = controls.sample(clip, p)
                    self.assertEqual(loop, clip in ("walk", "run", "idle"))
                    if loop:
                        self.assertEqual(frames[0], frames[-1])
                    if clip == "attack":
                        self.assertEqual(len(frames), 23)
                        self.assertLess(frames[8]["r_wrist"][1], -0.4)
                        self.assertEqual(frames[0], frames[-1])
        original = motion.validate({})
        controls_a, _ = controls.sample("attack", original)
        update = {
            "clip": "attack",
            "channel": "r_wrist",
            "at": 8 / 22,
            "radius": 0.2,
            "offset": [0.0, 0.0, 0.05],
        }
        changed, _ = controls.sample("attack", {**original, "edits": [update]})
        self.assertAlmostEqual(changed[8]["r_wrist"][2] - controls_a[8]["r_wrist"][2], 0.05)
        self.assertEqual(changed[0], controls_a[0])
        with self.assertRaises(ValueError):
            controls.sample("attack", {**original, "edits": [update] * 3})
        captured, _ = controls.sample("attack", original, take())
        self.assertEqual(len(captured), 23)
        self.assertNotEqual(captured[8], controls_a[8])
        self.assertEqual(captured[0], controls_a[0])
        recorded, loop = controls.sample("walk", original, take())
        self.assertTrue(loop)
        self.assertEqual(len(recorded), 21)
        self.assertEqual(recorded[0], recorded[-1])


def unpack(data):
    size, kind = struct.unpack_from("<I4s", data, 12)
    if kind != b"JSON":
        raise ValueError("Invalid GLB")
    return json.loads(data[20 : 20 + size]), data[28 + size :]


@unittest.skipUnless(os.getenv("BLENDER"), "Set BLENDER to run the real background bake")
class MotionBakeTest(unittest.TestCase):
    def test_generate_reuse_and_retarget(self):
        with tempfile.TemporaryDirectory() as tmp:
            first = Path(tmp) / "original"
            first.mkdir()
            info = motion.generate({"_palette": {"primary": "#FA4507"}}, first)
            original = (first / "model.glb").read_bytes()
            doc, binary = unpack(original)
            self.assertEqual(info["bytes"], len(original))
            self.assertEqual(info["clips"]["attack"]["impact_tick"], 8)
            self.assertLess(info["clips"]["attack"]["max_grip_bend_deg"], 60)
            self.assertEqual([c["name"] for c in doc["animations"]], list(motion.CLIPS))
            skin = doc["skins"][0]
            self.assertEqual(len(skin["joints"]), 16)
            self.assertEqual(doc["nodes"][skin["joints"][info["hand_joint"]]]["name"], "Hand.R")
            self.assertTrue(any("mesh" in n and n["name"] == "Head" for n in doc["nodes"]))
            for clip in doc["animations"]:
                report = info["clips"][clip["name"]]
                self.assertEqual(len(clip["samplers"]), 17)
                for sampler in clip["samplers"]:
                    self.assertEqual(sampler["interpolation"], "LINEAR")
                    timing = doc["accessors"][sampler["input"]]
                    self.assertEqual(timing["min"], [0])
                    self.assertAlmostEqual(timing["max"][0], report["ticks"] / 60, places=5)
                    output = doc["accessors"][sampler["output"]]
                    self.assertEqual(output["count"], report["ticks"] + 1)
                    if output["type"] == "VEC4":
                        start = doc["bufferViews"][output["bufferView"]]["byteOffset"]
                        rows = [
                            struct.unpack_from("<4f", binary, start + 16 * i)
                            for i in range(output["count"])
                        ]
                        self.assertTrue(all(abs(math.hypot(*q) - 1) < 1e-5 for q in rows))
                        if report["loop"]:
                            self.assertLess(math.dist(rows[0], rows[-1]), 1e-5)
            repeat = Path(tmp) / "repeat"
            repeat.mkdir()
            motion.generate({"_source": first / "model.glb"}, repeat)
            self.assertEqual(original, (repeat / "model.glb").read_bytes())
            changed = Path(tmp) / "changed"
            changed.mkdir()
            capture = Path(tmp) / "example.pose.json"
            capture.write_text(json.dumps(take()))
            result = motion.generate(
                {"_source": first / "model.glb", "_take": capture, "_slot": "attack"}, changed
            )
            self.assertEqual(result["clips"]["attack"]["take_frames"], 3)
            edited = (changed / "model.glb").read_bytes()
            self.assertNotEqual(original, edited)
            after, _ = unpack(edited)
            for key in ("meshes", "skins", "nodes", "materials"):
                self.assertEqual(doc[key], after[key])
            self.assertEqual((first / "model.glb").read_bytes(), original)
            with self.assertRaises(FileExistsError):
                motion.generate({}, first)

    def test_invalid_rig_is_not_published(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "unbound.glb"
            source.write_bytes(b"invalid" * 8)
            with self.assertRaises(ValueError):
                motion.generate({"_source": source}, Path(tmp))
            self.assertFalse((Path(tmp) / "model.glb").exists())


if __name__ == "__main__":
    unittest.main()
