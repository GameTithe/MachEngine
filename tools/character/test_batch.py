from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image

from batch import Queue, commands


class BatchTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.job = Path(temp.name)
        self.queue = Queue(self.job)
        self.source = self.job / "참조 사진.jpg"
        Image.new("RGB", (10, 10)).save(self.source)

    def steps(self, item, project=None):
        return [args for _, args in commands(item, self.queue.folder(item), project, "assetcook")]

    def test_reference_snapshot_and_independent_attempts(self):
        a, b = self.queue.add("  고양이  ", self.source, 2)
        c, = self.queue.add("", self.source, 1)
        self.source.unlink()
        self.assertEqual([i["attempt"] for i in self.queue.items], [1, 2, 1])
        self.assertEqual(Queue(self.job).items, [a, b, c])
        self.assertNotEqual(self.queue.folder(a), self.queue.folder(b))
        with Image.open(a["image"]) as img:
            self.assertEqual(img.format, "PNG")
        concept, sheet, build, publish = self.steps(a, self.job)
        self.assertEqual([step[0] for step in (concept, sheet, build, publish)],
                         ["concept", "turnaround", "build", "publish"])
        self.assertIn("--prompt=고양이", concept)
        self.assertIn(a["image"], concept)
        self.assertIn("--rig", build)
        self.assertIn("high", build)
        self.assertNotEqual(build[build.index("--seed")+1], self.steps(b)[2][-1])
        sheet, build = self.steps(c)
        self.assertIn(c["image"], sheet)

    def test_restart_and_retry(self):
        item, = self.queue.add("-request", None, 1)
        self.queue.update(item, status="running")
        with self.assertRaises(ValueError):
            self.queue.remove(item)
        folder = self.queue.folder(item)
        (folder / "concept.png").touch()
        self.queue = Queue(self.job)
        item, = self.queue.items
        self.assertEqual(item["status"], "pending")
        self.assertEqual(self.steps(item)[0][0], "turnaround")
        (folder / "sheet.png").touch()
        self.queue.update(item, status="failed", error="offline")
        self.queue.retry(item)
        self.assertEqual(item["error"], "")
        self.assertIn("--retry", self.steps(item)[0])
        for name in ("build.json", "model.glb", "preview.png"):
            (folder / name).touch()
        self.assertEqual(self.steps(item, self.job)[0][0], "publish")
        self.queue.remove(item)
        self.assertEqual(Queue(self.job).items, [])
        self.assertTrue((folder / "model.glb").is_file())

    def test_invalid_input_and_failed_save_do_not_modify_queue(self):
        for count in (0, 100, 1.2, True):
            with self.assertRaises(ValueError):
                self.queue.add("test", None, count)
        with self.assertRaises(ValueError):
            self.queue.add("  ", "", 1)
        item, = self.queue.add("test", None, 1)
        with patch("batch.save", side_effect=OSError), self.assertRaises(OSError):
            self.queue.update(item, status="done")
        self.assertEqual(item["status"], "pending")
        self.assertEqual(self.queue.items, Queue(self.job).items)

    def test_resume_avoids_duplicate_gpu_submission(self):
        from pipeline import server_has_job
        with patch("pipeline.requests.get") as get:
            response = get.return_value
            response.json.return_value = {"queue_running": [[0, "active"]], "queue_pending": []}
            self.assertTrue(server_has_job("local", "active"))
            self.assertEqual(get.call_count, 1)
            empty = {"queue_running": [], "queue_pending": []}
            response.json.side_effect = [empty, {"complete": {}}, empty, {}]
            self.assertTrue(server_has_job("local", "complete"))
            self.assertFalse(server_has_job("local", "expired"))
