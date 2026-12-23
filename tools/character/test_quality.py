import argparse
import contextlib
import io
from pathlib import Path
import sys
import json
import struct
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image

from pipeline import checked_piece, PARTS, main, plan, verify_export


class QualityTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.job = Path(folder.name)
        sheet = self.job/"approved.png"
        image = Image.new("RGBA", (512, 210))
        for i in range(4):
            image.paste("white", (128*i+10, 5, 128*i+111, 205))
        image.save(sheet)
        self.args = argparse.Namespace(sheet=sheet, cuts=(.58, .26),
                                       **{part+"_sheet": None for part in PARTS})

    def test_presets(self):
        for mode, parts in (("fast", []), ("standard", ["head"]),
                            ("high", ["head", "upper", "lower"])):
            self.args.quality = mode
            level, cuts, sheets = plan(self.args, self.job)
            self.assertEqual(level, mode)
            self.assertEqual(list(sheets), parts)
            self.assertTrue(all(p.is_file() for p in sheets.values()))
        self.args.quality = "ultra"
        with self.assertRaises(ValueError):
            plan(self.args, self.job)
        self.args.hands_sheet = self.args.sheet
        self.args.hair_sheet = self.args.sheet
        self.assertEqual(list(plan(self.args, self.job)[2]), list(PARTS))

    def test_preserve_approved_detail(self):
        self.args.quality = "high"
        self.args.head_sheet = self.args.sheet
        self.assertEqual(plan(self.args, self.job)[2]["head"], self.args.sheet)
        self.args.head_sheet = self.job/"sheets"/"lower.png"
        with self.assertRaises(ValueError):
            plan(self.args, self.job)
        self.args.quality = "fast"
        with self.assertRaises(ValueError):
            plan(self.args, self.job)

    def test_require_explicit_approval(self):
        for command in ("turnaround --reference ref --output sheet",
                        "detail --part hands --reference ref --output hands",
                        "build --sheet ref --job job", "publish --job job --project project"):
            with patch.object(sys, "argv", ["pipeline", *command.split()]), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as error:
                    main()
                self.assertEqual(error.exception.code, 2)

    def test_retry_only_fragmented_piece(self):
        def source(vertices):
            doc = dict(meshes=[dict(primitives=[dict(indices=0, attributes={"POSITION": 1, "TEXCOORD_0": 2})])],
                       accessors=[dict(count=300000), dict(count=vertices), dict(count=vertices)])
            data = json.dumps(doc).encode()
            path = self.job/f"{vertices}.glb"
            path.write_bytes(struct.pack("<4sIII4s", b"glTF", 2, 20+len(data), len(data), b"JSON")+data)
            return path
        self.args.seed = 42
        bad, good = source(98000), source(65000)
        with patch("pipeline.create_mesh", side_effect=[bad, good]) as create, contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(checked_piece(self.args, "lower", self.args.sheet, self.job), (good, 83))
            self.assertEqual([call.args[0].seed for call in create.call_args_list], [42, 83])
            self.assertEqual(self.args.seed, 42)
        self.args.lower_seed = 1234
        with patch("pipeline.create_mesh", return_value=good):
            self.assertEqual(checked_piece(self.args, "lower", self.args.sheet, self.job), (good, 1234))
            self.assertEqual(checked_piece(self.args, "head", self.args.sheet, self.job), (good, 42))
        with patch("pipeline.create_mesh", return_value=bad), contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaises(ValueError):
                checked_piece(self.args, "lower", self.args.sheet, self.job)

    def test_reject_partial_rig(self):
        doc = dict(meshes=[dict(primitives=[dict(indices=0, attributes={"JOINTS_0": 1, "WEIGHTS_0": 2})])],
                   accessors=[dict(count=6)], skins=[dict(joints=[0])],
                   nodes=[dict(name="Head"), dict(mesh=0, skin=0)])
        self.assertEqual(verify_export(doc, True), 2)
        del doc["nodes"][1]["skin"]
        with self.assertRaises(ValueError):
            verify_export(doc, True)
