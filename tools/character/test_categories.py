"""Category routing and the exact art directions at both provider boundaries."""
import base64
import contextlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image

from batch import Queue, commands
from categories import CATEGORIES, COMMON, FOUR_VIEWS, PARTS, art_prompt
import pipeline


class CategoryTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.job = Path(tmp.name)
        self.ref = self.job / "input.png"
        Image.new("RGB", (64, 64)).save(self.ref)

    def cli(self, *args):
        with patch.object(sys, "argv", ["pipeline", *map(str, args)]):
            pipeline.main()

    def test_final_prompts_for_creation_edits_and_four_views(self):
        with patch("codex_art.generate", return_value=self.ref.read_bytes()) as generate:
            for key, profile in CATEGORIES.items():
                for mode in ("create", "edit", "sheet"):
                    with self.subTest(category=key, mode=mode):
                        args = ["--category", key, "--output", self.job / f"{key}-{mode}.png"]
                        if mode != "create":
                            args += ["--reference", self.ref]
                        if mode == "sheet":
                            self.cli("turnaround", "--approve", *args)
                        else:
                            self.cli("concept", "--prompt", "청록색", *args)
                        prompt, reference = generate.call_args.args
                        self.assertEqual(reference, None if mode == "create" else self.ref)
                        self.assertIn(COMMON, prompt)
                        self.assertIn(profile.direction, prompt)
                        self.assertIn("No lighting effects", prompt)
                        self.assertIn("No visual effects", prompt)
                        self.assertEqual("A-pose" in prompt, key == "character")
                        self.assertEqual("Both hands empty" in prompt, key == "character")
                        self.assertEqual(FOUR_VIEWS in prompt, mode == "sheet")
                        self.assertEqual("청록색" in prompt, mode != "sheet")

    def test_api_uses_same_prompt_without_a_real_request(self):
        with patch.dict(os.environ, OPENAI_API_KEY="test"), patch("pipeline.requests.post") as post:
            png = base64.b64encode(self.ref.read_bytes()).decode()
            post.return_value.json.return_value = {"data": [{"b64_json": png}]}
            self.cli("concept", "--provider", "api", "--category", "prop", "--prompt", "나침반",
                     "--output", self.job / "prop.png")
            self.assertEqual(post.call_args.kwargs["json"]["prompt"], art_prompt("prop", "concept", "나침반"))
            self.cli("turnaround", "--provider", "api", "--reference", self.ref,
                     "--approve", "--output", self.job / "views.png")
            self.assertEqual(post.call_args.kwargs["data"]["prompt"], art_prompt("character", "turnaround"))

    def test_detail_is_isolated(self):
        for part, direction in PARTS.items():
            prompt = art_prompt("character", "detail", part=part)
            self.assertIn(COMMON, prompt)
            self.assertIn(FOUR_VIEWS, prompt)
            self.assertIn(direction, prompt)
            self.assertNotIn("full body", prompt)

    def test_mixed_queue_resumes_original_profile(self):
        queue = Queue(self.job)
        for key in CATEGORIES:
            queue.add("test", self.ref, 2, category=key)
        queue = Queue(self.job)
        for item in queue.items:
            key = item["category"]
            folder = queue.folder(item)
            concept, sheet, build = [args for _, args in commands(item, folder, None, None)]
            for args in (concept, sheet, build):
                self.assertEqual(args[args.index("--category") + 1], key)
            self.assertEqual("--rig" in build, key == "character")
            self.assertEqual("high" in build, key == "character")
            (folder / "concept.png").touch()
            queue.update(item, status="failed")
            queue.retry(item)
            self.assertEqual(next(commands(item, folder, None, None))[1], sheet)
        item, = queue.add("", self.ref, 1, category="weapon")
        _, args = next(commands(item, queue.folder(item), None, None))
        self.assertEqual(args[0], "turnaround")
        self.assertIn("weapon", args)
        self.assertIn(item["image"], args)

    def test_old_queue_and_invalid_categories(self):
        queue = Queue(self.job)
        item, = queue.add("test", None, 1)
        del item["category"]
        queue.path.write_text(json.dumps([item]))
        self.assertEqual(Queue(self.job).items[0]["category"], "character")
        with self.assertRaises(ValueError):
            queue.add("test", None, 1, category="unknown")
        with contextlib.redirect_stderr(io.StringIO()), patch("local_runtime.ensure_runtime") as runtime:
            for invalid in [["--rig"], ["--quality", "high"], ["--cuts", ".6", ".3"],
                            ["--head-sheet", self.ref], ["--lower-seed", "1"]]:
                with self.assertRaises(SystemExit):
                    self.cli("build", "--category", "vehicle", "--approve", "--auto-runtime",
                             "--sheet", self.ref, "--job", self.job, *invalid)
            with self.assertRaises(SystemExit):
                self.cli("detail", "--category", "prop", "--part", "hands", "--approve",
                         "--reference", self.ref, "--output", self.job / "invalid.png")
            runtime.assert_not_called()

    def test_wide_asset_single_mesh_and_budget(self):
        sheet = self.job / "sheet.png"
        image = Image.new("RGBA", (800, 300))
        for col in range(4):
            image.paste("blue", (col * 200 + 10, 120, col * 200 + 190, 170))
        image.save(sheet)
        with self.assertRaises(ValueError):
            pipeline.views(sheet)
        with (patch("pipeline.make") as make, patch("parts.split") as split,
              patch("local_runtime.modeling_slot", return_value=contextlib.nullcontext())):
            for key, profile in CATEGORIES.items():
                if profile.humanoid:
                    continue
                self.cli("build", "--category", key, "--approve", "--sheet", sheet, "--job", self.job)
                args, = make.call_args.args
                self.assertEqual(args.triangles, profile.triangles)
                self.assertEqual(pipeline.plan(args, self.job), ("fast", None, {}))
                self.assertFalse(args.rig)
            split.assert_not_called()

    def test_unequal_object_views_preserve_full_silhouettes(self):
        path = self.job / "chest.png"
        image = Image.new("RGBA", (1000, 500))
        for lo, hi in ((10, 295), (310, 490), (510, 790), (810, 990)):
            image.paste("yellow", (lo, 100, hi, 400))
        image.save(path)
        frames, _ = pipeline.views(path, allow_wide=True)
        self.assertEqual([Image.open(io.BytesIO(f)).width for f in frames], [285, 180, 280, 180])
