"""Local checkpoint and worker retries. No model service, Blender or assetcook."""
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import patch
from uuid import uuid4

from asset_generation import Attempt, GenerationError, MAX_FIXES, RejectedArt
from asset_library import Library, digest, new_asset, save_json, version_record
from asset_worker import handle
from test_asset_quality import cube


FIXTURES = Path(__file__).resolve().parents[2] / "tests" / "fixtures" / "assets"


class AttemptRecoveryTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.project = Path(temp.name).resolve()
        save_json(self.project / "project.maha.json", {"project_id": str(uuid4())})
        self.library = Library(self.project)
        for name in ("asset_generation.generate", "asset_generation.inspect_image",
                     "asset_generation.subprocess.Popen", "quality._blender", "quality_review.review",
                     "asset_jobs.publish_model"):
            guard = patch(name, side_effect=AssertionError("unexpected call: " + name))
            mock = guard.start()
            self.addCleanup(guard.stop)
            self.addCleanup(mock.assert_not_called)

    def ask(self, action, **fields):
        return handle(self.library, dict(action=action, **fields), None)

    def job(self):
        return self.library.read()["queue"][0]

    def prepared(self, *, repair=False):
        self.ask("enqueue", items=[dict(category="prop", prompt="maple crate", repair=repair)])
        attempt = Attempt(self.library, self.job(), lambda stage: None)
        for key in ("concept", "sheet"):
            file = attempt.root / (key + ".png")
            shutil.copyfile(FIXTURES / "material.png", file)
            attempt.state[key] = self.library.relative(file)
            attempt.state[key + "_valid"] = digest(file)
        attempt.persist()
        return attempt

    def cached_mesh(self, *, invalid=False):
        attempt = self.prepared()
        mesh = attempt.root / "mesh"
        mesh.mkdir()
        model, manifest = mesh / "model.glb", mesh / "build.json"
        def remove_uv(doc, _):
            doc["meshes"][0]["primitives"][0]["attributes"].pop("TEXCOORD_0")
        model.write_bytes(cube(remove_uv if invalid else None))
        save_json(manifest, {"seed": attempt.job["seed"]})
        inputs = dict(category="prop", seed=attempt.job["seed"], sheet=attempt.state["sheet_valid"],
                      overrides={}, details={})
        attempt.state["built"] = dict(inputs=inputs, model=digest(model), manifest=digest(manifest))
        attempt.persist()
        return model

    def test_invalid_cached_glb_gets_fresh_seed_and_keeps_rejected_checkpoint(self):
        model = self.cached_mesh(invalid=True)
        before = digest(model)
        self.assertEqual(self.ask("run")["failed"], 1)
        failed = self.job()
        self.assertTrue(failed["regenerate"])
        self.assertIn("UV", failed["error"])
        self.ask("retry", job=failed["id"], start=False)
        retried = self.job()
        self.assertNotEqual(retried["seed"], failed["seed"])
        self.assertNotEqual(retried["run_id"], failed["id"])
        self.assertEqual(digest(model), before)

    def test_validate_of_invalid_existing_model_never_requests_regeneration(self):
        source = self.project / "import.glb"
        source.write_bytes(b"bad GLB")
        asset = new_asset("prop", "crate")
        original = version_record(asset, model=source.name, sha256=digest(source), seed=28)
        asset["versions"].append(original)
        with self.library.edit() as state:
            state["assets"].append(asset)
        self.assertEqual(self.ask("validate", asset=asset["id"], version=original["id"])["failed"], 1)
        failed = self.job()
        self.assertFalse(failed.get("regenerate"))
        self.ask("retry", job=failed["id"], start=False)
        self.assertEqual(self.job()["seed"], 28)
        self.assertNotIn("run_id", self.job())
        self.assertEqual(self.library.read()["assets"][0]["versions"], [original])

    def test_exhausted_uv_sheet_and_mesh_repair_require_new_attempt(self):
        attempt = self.prepared(repair=True)
        attempt.state["repairs"] = ["prior repair"] * MAX_FIXES
        for message in ("Review prop sheet before rebuilding. Previous model preserved.",
                        "ValueError: Empty or too small left view",
                        "ValueError: Neck not visible in silhouette; provide explicit cuts",
                        "ValueError: Expected indexed triangles"):
            with self.subTest(message=message), patch.object(attempt, "build", side_effect=GenerationError(message)):
                with self.assertRaises(RejectedArt):
                    attempt.run()

    def test_mesh_repair_reuses_approved_views_and_retains_seed_after_disconnect(self):
        initial = self.prepared(repair=True)
        errors = [GenerationError("ValueError: Expected indexed triangles"),
                  GenerationError("HTTP timeout: /view?file=source.glb")]
        with patch.object(Attempt, "build", side_effect=errors) as build:
            self.assertEqual(self.ask("run")["failed"], 1)
            self.assertEqual(build.call_count, 2)
        failed = self.job()
        self.assertFalse(failed["regenerate"])
        self.ask("retry", job=failed["id"], start=False)
        resumed = Attempt(self.library, self.job(), lambda stage: None)
        self.assertEqual(resumed.state["seed"], initial.state["seed"] + 101)
        self.assertEqual(len(resumed.state["repairs"]), 1)
        for key in ("concept", "sheet"):
            self.assertEqual(resumed.image(key, None), initial.path(key))

    def test_blender_geometry_error_survives_subprocess_wrapper(self):
        self.prepared()
        with patch("asset_generation.subprocess.Popen") as launch:
            process = launch.return_value.__enter__.return_value
            process.stdout = [b"ValueError: Empty arm region\n", b"subprocess.CalledProcessError: exit 1\n"]
            process.wait.return_value = 1
            self.assertEqual(self.ask("run")["failed"], 1)
        self.assertTrue(self.job()["regenerate"])
        self.assertEqual(self.job()["error"], "Empty arm region")

    def test_download_failure_preserves_approved_views_and_repair_budget(self):
        attempt = self.prepared(repair=True)
        with patch.object(Attempt, "build", side_effect=GenerationError("HTTP timeout: /view?file=source.glb")):
            self.assertEqual(self.ask("run")["failed"], 1)
        failed = self.job()
        self.assertFalse(failed.get("regenerate"))
        self.ask("retry", job=failed["id"], start=False)
        retry = Attempt(self.library, self.job(), lambda stage: None)
        self.assertEqual(retry.job["seed"], attempt.job["seed"])
        self.assertEqual(retry.state, attempt.state)

    def test_blender_unavailable_keeps_built_mesh(self):
        self.cached_mesh()
        failure = dict(renders=[], model_path="", stage="model", issues=[
            dict(severity="critical", action="review", problem="Blender unavailable")])
        with patch("asset_generation.inspect_model", return_value=failure):
            self.assertEqual(self.ask("run")["failed"], 1)
        self.assertFalse(self.job().get("regenerate"))
        self.assertEqual(self.job()["error"], "Blender unavailable")

    def test_unavailable_assessment_cannot_hide_a_later_deterministic_failure(self):
        attempt = self.prepared()
        attempt.state["best"] = dict(quality=dict(visual={"status": "unavailable"},
                                                 repairs=[], renders=[]))
        with patch.object(attempt, "build", side_effect=GenerationError("GLB has no mesh")):
            with self.assertRaisesRegex(RejectedArt, "GLB has no mesh"):
                attempt.run()

    def test_completed_critical_review_supersedes_unavailable_local_score(self):
        model = self.cached_mesh()

        def report(name, score, status, action):
            render = self.project / (name + ".png")
            shutil.copyfile(FIXTURES / "material.png", render)
            return dict(model_path=str(model), renders=[str(render)], stage="model", repairs=[],
                        score=score, status="blocked", critical=True, eligible=False,
                        visual={"status": status}, issues=[
                            dict(severity="critical", action=action, problem=name)])

        reports = [report("offline", 100, "unavailable", "review"),
                   report("missing handle", 60, "complete", "regenerate")]
        with patch("asset_generation.inspect_model", side_effect=reports) as inspect:
            self.assertEqual(self.ask("run")["failed"], 1)
            prior = self.job()
            self.assertFalse(prior["regenerate"])
            self.assertEqual(self.ask("retry", job=prior["id"], start=True)["failed"], 1)
            self.assertEqual(inspect.call_count, 2)
        job = self.job()
        self.assertEqual(job["seed"], prior["seed"])
        self.assertEqual(job["error"], "missing handle")
        self.assertTrue(job["regenerate"])
        versions = self.library.read()["assets"][0]["versions"]
        self.assertEqual([v["score"] for v in versions], [100, 60])
        self.assertEqual(versions[1]["quality"]["history"][0]["issues"][0]["problem"], "offline")


if __name__ == "__main__":
    unittest.main()
