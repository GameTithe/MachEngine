"""Offline planner, storage boundaries and opt-in assetcook lifecycle tests."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools.creative import plan, worker

BASE = dict(avatar=None, weapon=None, motion=None, props=[], effects=[], allow_art=False)
SWORD = dict(method="blender", category="weapon", shape="sword", prompt="Jade sword")
SLASH = dict(trigger="slash", style="slash")


class Planner(unittest.TestCase):
    def test_compose_local_defaults(self):
        request = dict(BASE, avatar={"method": "atlas"}, weapon=SWORD, effects=[SLASH])
        parsed = plan.validate(request)
        self.assertEqual(parsed["motion"]["style"], "sword")
        self.assertEqual(parsed["effects"][0]["trigger"], "slash")
        self.assertNotIn("allow_art", parsed)
        self.assertNotIn("seed", request["weapon"])

    def test_all_remote_routes_have_one_gate(self):
        for items in (
            dict(avatar=dict(method="pixal", category="character", prompt="A golem")),
            dict(weapon=dict(method="pixal", category="weapon", prompt="Vine sword")),
            dict(effects=[dict(style="custom", trigger="death", prompt="Quartz cloud")]),
            dict(props=[dict(name="Totem", translation=[1, 1, 0], replace=None,
                             model=dict(method="pixal", category="prop", prompt="Moss stone"))]),
        ):
            with self.subTest(items=items):
                command = dict(BASE, **items)
                with self.assertRaisesRegex(ValueError, "ChatGPT"):
                    plan.validate(command)
                plan.validate(dict(command, allow_art=True))

    def test_invalid_inputs_before_worker_start(self):
        for patch in (
            {}, {"allow_art": 1, "weapon": SWORD}, {"weapon": "file.glb"}, {"avatar": SWORD},
            {"effects": [SLASH, SLASH]}, {"effects": [dict(SLASH, loop=True)]},
            {"effects": [dict(SLASH, graph="x")]}, {"effects": [SLASH] * 6},
            {"motion": {"_source": "C:/other.glb"}}, {"motion": {"take": {"slot": "idle", "sha256": "../x"}}},
            {"motion": {"_take": "ignored"}}, {"motion": {"take": {"slot": "dance", "sha256": "a" * 64}}},
            {"weapon": dict(SWORD, prompt="", code="x")}, {"command": "x", "weapon": SWORD},
        ):
            with self.subTest(patch=patch), self.assertRaises(ValueError):
                plan.validate(dict(BASE, **patch))

    def test_props_cannot_escape_bounds_or_replace_twice(self):
        prop = dict(name="Sword", translation=[1.5, 1, 0], replace=plan.ARENA, model=SWORD)
        plan.validate(dict(BASE, props=[prop]))
        for batch in ([prop, prop], [dict(prop, translation=[1, 0, float("inf")])],
                      [dict(prop, name="")], [dict(prop, replace=None)] * 5):
            with self.subTest(batch=batch), self.assertRaises(ValueError):
                plan.validate(dict(BASE, props=batch))

    def test_same_document_reuse_and_tamper(self):
        data = b'{"nodes":[]}'
        sha = hashlib.sha256(data).hexdigest()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            worker.save_effect(root, data, sha)
            worker.save_effect(root, data, sha)
            doc = root / "assets/vfx" / (sha + ".json")
            doc.write_bytes(b"customized")
            with self.assertRaises(ValueError):
                worker.save_effect(root, data, sha)
            with self.assertRaises(ValueError):
                worker.save_effect(root, b"wrong", sha)
            self.assertEqual(doc.read_bytes(), b"customized")
            self.assertEqual(list(doc.parent.iterdir()), [doc])

    def test_only_verified_local_snapshots_reach_blender(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve() / "project"
            root.mkdir()
            model = root / "model.glb"
            model.write_bytes(b"1234" * 8)
            outside = root.parent / "other.glb"
            outside.write_bytes(model.read_bytes())
            digest = hashlib.sha256(model.read_bytes()).hexdigest()
            info = {"source": "model.glb", "source_sha256": digest}
            dest = root.parent / "snapshot.glb"
            for path in (str(outside), "../other.glb", str(model), "model.glb:other.glb"):
                with self.assertRaises(ValueError):
                    worker.safe_source(root, dict(info, source=path), dest)
            self.assertFalse(dest.exists())
            worker.safe_source(root, info, dest)
            model.write_bytes(b"abcd" * 8)
            with self.assertRaises(ValueError):
                worker.safe_source(root, info, dest)
            self.assertEqual(dest.read_bytes(), outside.read_bytes())


@unittest.skipUnless(os.getenv("MAHA_BIN"), "Set MAHA_BIN to the folder with maha.exe and assetcook.exe")
class NativeAssets(unittest.TestCase):
    def test_repeated_import_keeps_hand_edited_target_source_and_variants(self):
        tools = Path(os.environ["MAHA_BIN"]).resolve()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            project = root / "Jade"
            subprocess.run([tools / "maha.exe", "project", "create", project, "--preset", "action.third_person.toon"],
                           check=True, capture_output=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

            def batch(index):
                folder = root / str(index)
                folder.mkdir()
                return worker.Production(project, tools / "assetcook.exe", folder)

            first = batch(1)
            shape = plan.validate(dict(BASE, weapon=SWORD))["weapon"]
            output, _ = first.run("model", shape)
            renamed = dict(reversed(list(shape.items())))
            renamed["prompt"] = "Same design on the opposite side"
            self.assertEqual(first.run("model", renamed)[0], output)
            self.assertEqual(len(first.steps), 1)
            source = output / "model.glb"
            owner = first.register(source)
            record = project / ".maha/assets/records" / (owner + ".json")
            info = json.loads(record.read_bytes())
            variants = project / "assets/artist.variants.json"
            variants.write_bytes((project / info["variants"]).read_bytes())
            first.assetcook("cook", "--id", owner, "--source", info["source"], "--style", "toon",
                            "--variants", "assets/artist.variants.json", "--target", "windows-x64-shipping")
            previous = record.read_bytes()
            self.assertEqual(batch(2).register(source), owner)
            self.assertEqual(record.read_bytes(), previous)
            old = project / info["source"]
            old.write_bytes(b"work in progress")
            restored = batch(3).register(source)
            self.assertNotEqual(restored, owner)
            self.assertEqual(record.read_bytes(), previous)
            self.assertEqual(old.read_bytes(), b"work in progress")
            self.assertEqual(batch(4).register(source), restored)


if __name__ == "__main__":
    unittest.main()
