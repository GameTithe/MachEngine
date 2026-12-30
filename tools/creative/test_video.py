"""Video is optional. Set MAHA_MOTION_LAB to exercise real local CPU tracking."""

import hashlib
import os
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from tools.creative import motion, video


class VideoGuardTest(unittest.TestCase):
    def test_limits(self):
        video._check_stream(60, 900, 15, 2160, 4096)
        for sample in (
            (0, 12, 0.4, 320, 240),
            (121, 50, 0.4, 320, 240),
            (90, 902, 10, 320, 240),
            (30, 600, 20, 320, 240),
            (30, 2, 0.10, 320, 240),
            (30, 20, 0.66, 4096, 4096),
            (30, 20, 0.66, 0, 0),
            (30, 20, float("nan"), 320, 240),
        ):
            with self.subTest(sample=sample), self.assertRaises(ValueError):
                video._check_stream(*sample)

    def test_invalid_input_fails_before_launch(self):
        with tempfile.TemporaryDirectory() as temp, patch.object(subprocess, "run") as launch:
            root = Path(temp)
            dest = root / "export.pose.json"
            source = root / "bad.mp4"
            source.write_bytes(b"#EXTM3U\n#EXT-X-VERSION:3\n")
            for value in (Path("relative.mp4"), "https://example.invalid/x", source, root / "missing.mp4"):
                with self.subTest(value=value), self.assertRaises(ValueError):
                    video.convert(value, dest)
            with source.open("wb") as stream:
                stream.write(b"0000ftyp")
                stream.truncate(video.MAX_BYTES + 1)
            with self.assertRaises(ValueError):
                video.convert(source, dest)
            source.write_bytes(b"0000ftyp" + bytes(20))
            with patch.dict(os.environ, MAHA_MOTION_LAB=str(root / "missing")):
                with self.assertRaisesRegex(ValueError, "MachMotionLab"):
                    video.convert(source, dest)
            self.assertFalse(dest.exists())
            dest.write_bytes(b"existing")
            with self.assertRaises(ValueError):
                video.convert(source, dest)
            self.assertEqual(dest.read_bytes(), b"existing")
            launch.assert_not_called()

    def test_timeout_stages_no_result(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "입력.mp4"
            dest = root / "export.pose.json"
            source.write_bytes(b"0000ftyp" + bytes(20))
            with (
                patch.object(video, "_installation", return_value=root),
                patch.object(
                    subprocess, "run", side_effect=subprocess.TimeoutExpired("extract", 180)
                ) as run,
                self.assertRaisesRegex(ValueError, "시간 초과"),
            ):
                video.convert(source, dest, lambda _: None)
            self.assertEqual(list(root.iterdir()), [source])
            self.assertNotIn(source, run.call_args.args[0])
            self.assertFalse(run.call_args.kwargs.get("shell"))
            self.assertEqual(run.call_args.kwargs["timeout"], 180)


@unittest.skipUnless(os.getenv("MAHA_MOTION_LAB"), "Set MAHA_MOTION_LAB for real CPU extraction")
class LocalVideoTest(unittest.TestCase):
    def test_pose_to_clip(self):
        source = Path(os.environ["MAHA_MOTION_LAB"]) / "samples/pose_1.mp4"
        if not source.is_file():
            self.skipTest("Requires the local synthetic pose_1.mp4 fixture")
        original = hashlib.sha256(source.read_bytes()).digest()
        with tempfile.TemporaryDirectory() as temp:
            dest = Path(temp) / "테스트.pose.json"
            report = video.convert(source, dest)
            self.assertEqual(report["backend"], "mediapipe")
            self.assertEqual(report["source_frames"], 120)
            self.assertGreaterEqual(report["detected_frames"], 100)
            take = motion.read_take(dest)
            self.assertEqual(len(take["joints"]), 120)
            self.assertEqual(take["fps"], 30)
            self.assertEqual(hashlib.sha256(source.read_bytes()).digest(), original)
            if os.getenv("BLENDER"):
                result = motion.generate({"style": "punch", "_take": dest, "_slot": "idle"}, Path(temp))
                idle = result["clips"]["idle"]
                self.assertEqual(idle["ticks"], 238)
                self.assertLess(idle["max_hand_error_mm"], 1)
                self.assertLess(idle["max_foot_error_mm"], 1)


if __name__ == "__main__":
    unittest.main()
