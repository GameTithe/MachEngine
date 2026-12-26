import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch
from uuid import uuid4

from PIL import Image

import codex_art


class CodexArtTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name)
        (self.home / ("codex.exe" if os.name == "nt" else "codex")).touch()
        env = patch.dict(os.environ, PATH=str(self.home),
                         CODEX_HOME=str(self.home), OPENAI_API_KEY="unused")
        env.start()
        self.addCleanup(env.stop)

    def test_login_required_without_api_fallback(self):
        with patch("codex_art.subprocess.run") as run:
            run.return_value = subprocess.CompletedProcess([], 0, b"", b"Logged in using an API key")
            with self.assertRaisesRegex(RuntimeError, "codex login"):
                codex_art.generate("test", None)
            self.assertEqual(run.call_count, 1)
            self.assertNotIn("OPENAI_API_KEY", run.call_args.kwargs["env"])

    def test_only_accept_current_thread_png(self):
        thread = str(uuid4())
        folder = self.home / "generated_images" / thread
        folder.mkdir(parents=True)
        ref = self.home / "source & name.png"
        Image.new("RGB", (10, 10)).save(ref)
        event = json.dumps(dict(type="thread.started", thread_id=thread))
        result = subprocess.CompletedProcess([], 0, event.encode(), b"")
        with self.assertRaises(RuntimeError):
            codex_art.read_result(self.home, result)
        generated = folder / "art.png"
        Image.new("RGB", (20, 20)).save(generated)
        prompt = "수정 & test"

        def run(cmd, **kwargs):
            if cmd[1] == "login":
                return subprocess.CompletedProcess([], 0, b"", b"Logged in using ChatGPT")
            self.assertIn("read-only", cmd)
            self.assertNotIn(prompt, cmd)
            self.assertTrue(kwargs["input"].endswith(prompt.encode()))
            self.assertEqual((Path(kwargs["cwd"]) / "reference.png").read_bytes(), ref.read_bytes())
            images = [Path(cmd[i+1]) for i, arg in enumerate(cmd) if arg == "--image"]
            self.assertEqual([p.name for p in images], ["reference.png", "style-0.png"])
            self.assertTrue(all(p.is_absolute() and p.parent == Path(kwargs["cwd"]).resolve() for p in images))
            return result

        with patch("codex_art.subprocess.run", run):
            self.assertEqual(codex_art.generate(prompt, ref, style_images=[ref]), generated.read_bytes())
        result.returncode = 1
        with self.assertRaises(RuntimeError):
            codex_art.read_result(self.home, result)
