import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from registry import Registry, MAX_EFFECT, exclusive, sha, validate


class RegistryTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name)
        self.project = self.home / "우리 게임"
        self.project.mkdir()
        (self.project / "project.maha.json").write_text("{}")
        with patch("registry.Path.home", return_value=self.home):
            self.reg = Registry(self.project)
        self.binding = dict(trigger="hit", offset=[0, 0, 1], scale=1.0, loop=False)
        self.data = b'{"schema_version":"0.1.0"}\n'

    def add(self, name="spark", data=None):
        return self.reg.update(self.reg.snapshot()[1], name, data=data or self.data, **self.binding)

    def test_requires_project_marker_and_keeps_jobs_outside(self):
        with self.assertRaises(ValueError):
            Registry(self.home)
        self.assertFalse(self.reg.work.is_relative_to(self.project))
        self.assertEqual(self.reg.snapshot(), ([], sha(b"")))
        self.assertFalse(self.reg.folder.exists())

    def test_preserve_other_effects_and_share_immutable_json(self):
        first, = self.add()
        self.assertEqual(first["sha256"], sha(self.data))
        both = self.add("Spark")
        original = self.reg.manifest.read_bytes()
        self.assertEqual(json.loads(original.decode("utf-8")), {"version": 1, "effects": both})
        self.assertEqual(len(list(self.reg.folder.glob("*.json"))), 2)
        self.reg.update(sha(original), "spark", enabled=False)
        changed, unchanged = self.reg.snapshot()[0]
        self.assertEqual(changed, dict(first, enabled=False))
        self.assertEqual(unchanged, both[1])
        self.reg.update(self.reg.snapshot()[1], "Spark")
        self.assertEqual(self.reg.snapshot()[0], [changed])
        self.assertEqual(self.reg.effect(changed), self.data)

    def test_reject_stale_snapshot_and_concurrent_writer(self):
        _, before = self.reg.snapshot()
        self.add()
        with self.assertRaisesRegex(RuntimeError, "새로고침"):
            self.reg.update(before, "spark")
        with exclusive(self.reg.work / "publish.lock"), self.assertRaises(RuntimeError):
            self.add("second")
        self.assertEqual(len(self.reg.snapshot()[0]), 1)

    def test_corruption_and_failed_replace_leave_old_manifest(self):
        item, = self.add()
        content = self.reg.manifest.read_bytes()
        replace = Path.replace

        def fail_manifest(temp, dest):
            if dest == self.reg.manifest:
                raise OSError("disk failure")
            return replace(temp, dest)
        with patch.object(Path, "replace", fail_manifest), self.assertRaises(OSError):
            self.add(data=b'{"other":true}')
        self.assertEqual(self.reg.manifest.read_bytes(), content)
        self.assertEqual(self.reg.effect(item), self.data)
        self.assertFalse(list(self.reg.folder.glob("*.tmp")))
        (self.reg.folder / (item["sha256"] + ".json")).write_bytes(b"bad")
        with self.assertRaises(ValueError):
            self.add()
        self.assertEqual(self.reg.manifest.read_bytes(), content)

    def test_reject_links_including_junction(self):
        outside = self.home / "outside"
        outside.mkdir()
        link = self.project / "assets"
        if os.name == "nt":
            subprocess.run(["powershell", "-NoProfile", "-Command",
                            "New-Item -ItemType Junction -Path $env:LINK -Target $env:TARGET | Out-Null"],
                           env={**os.environ, "LINK": str(link), "TARGET": str(outside)},
                           check=True, creationflags=subprocess.CREATE_NO_WINDOW)
            self.addCleanup(link.rmdir)
        else:
            link.symlink_to(outside, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "접합점"):
            self.add()
        self.assertFalse(list(outside.iterdir()))

    def test_invalid_inputs(self):
        item, = self.add()
        for bad in [dict(id="../escape"), dict(id=""), dict(id="a" * 65), dict(trigger="miss"),
                    dict(sha256="0" * 63 + "Z"), dict(offset=[0, 0, 1001]), dict(enabled=1),
                    dict(offset=[1, 2]), dict(scale=True), dict(scale=float("nan")), dict(loop=True)]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                validate([dict(item, **bad)])
        with self.assertRaises(ValueError):
            validate([item, item])
        with self.assertRaises(ValueError):
            validate([dict(item, id=str(i)) for i in range(33)])
        with self.assertRaises(ValueError):
            self.add(data=b"A" * (MAX_EFFECT + 1))
        for raw in [b"{}", b"null", b'{"version":1,"effects":[],"effects":[]}',
                    b'{"version":true,"effects":[]}', b"[" * 65537]:
            self.reg.manifest.write_bytes(raw)
            with self.assertRaises(ValueError):
                self.add()
            self.assertEqual(self.reg.manifest.read_bytes(), raw)


if __name__ == "__main__":
    unittest.main()
