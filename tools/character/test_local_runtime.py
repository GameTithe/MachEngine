import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import local_runtime


class LocalRuntimeTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name) / "MachAI"
        self.blender = self.base / "blender.exe"
        for path in (self.blender, self.base / "ComfyUI/main.py", self.base / ".venv/Scripts/python.exe"):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        self.idle = dict(queue_running=[], queue_pending=[])
        self.patched(patch.dict(os.environ, BLENDER=str(self.blender)))
        self.patched(patch("local_runtime.Path.home", return_value=self.base.parent))
        self.start = self.patched(patch("local_runtime.subprocess.Popen"))
        self.start.return_value.poll.return_value = None
        self.queue = self.patched(patch("local_runtime._queue"))

    def patched(self, target):
        self.addCleanup(target.stop)
        return target.start()

    def test_reuse_external_server(self):
        self.queue.return_value = self.idle
        with local_runtime.ensure_runtime() as path:
            self.assertEqual(path, str(self.blender))
        self.start.assert_not_called()

    def test_idle_owned_server_stops_after_build_error(self):
        self.queue.side_effect = [None, self.idle, self.idle]
        with self.assertRaisesRegex(ValueError, "invalid"):
            with local_runtime.ensure_runtime():
                raise ValueError("invalid")
        self.assertEqual(self.start.call_args.args[0][0], self.base / ".venv/Scripts/python.exe")
        self.start.return_value.terminate.assert_called_once()

    def test_leave_busy_or_unknown_owned_server_running(self):
        for state in (dict(queue_running=[1], queue_pending=[]), dict(queue_running=[], queue_pending=[2]),
                      RuntimeError("queue unavailable")):
            self.queue.side_effect = [None, self.idle, state]
            with local_runtime.ensure_runtime():
                pass
            self.start.return_value.terminate.assert_not_called()

    def test_startup_failure(self):
        self.queue.return_value = None
        self.start.return_value.poll.return_value = 1
        with self.assertRaisesRegex(RuntimeError, "ComfyUI"):
            with local_runtime.ensure_runtime():
                self.fail("build started before server")

    def test_startup_timeout(self):
        self.queue.return_value = None
        with patch("local_runtime.time.monotonic", side_effect=[0, 181]):
            with self.assertRaises(TimeoutError):
                with local_runtime.ensure_runtime():
                    self.fail("build started before server")
        self.start.return_value.terminate.assert_called_once()

    def test_invalid_blender_does_not_start_server(self):
        self.blender.unlink()
        with self.assertRaises(FileNotFoundError):
            with local_runtime.ensure_runtime():
                self.fail("build started without Blender")
        self.start.assert_not_called()

class ModelingSlotTests(unittest.TestCase):
    def test_second_process_waits_for_release(self):
        import subprocess
        import sys

        script = ("from local_runtime import modeling_slot\n"
                  "print('ready', flush=True)\n"
                  "with modeling_slot(): print('acquired', flush=True)")
        with local_runtime.modeling_slot():
            child = subprocess.Popen([sys.executable, "-X", "utf8", "-c", script],
                                     cwd=Path(__file__).parent, stdout=subprocess.PIPE,
                                     encoding="utf8", creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            self.addCleanup(child.stdout.close)
            self.addCleanup(child.wait, 5)
            self.addCleanup(child.kill)
            self.assertEqual(child.stdout.readline().strip(), "ready")
            with self.assertRaises(subprocess.TimeoutExpired):
                child.wait(timeout=0.4)
        self.assertEqual(child.wait(timeout=5), 0)
        self.assertIn("acquired", child.stdout.read())
