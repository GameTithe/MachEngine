"""Queue and provenance faults. Native integration is tested by studio_asset_studio.mjs."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from uuid import uuid4

from PIL import Image

from asset_generation import Attempt, GenerationError, MAX_FIXES
from asset_jobs import activate
from asset_library import Library, digest, read_json, save_json, select_version
from asset_styles import styled_prompt
from asset_worker import handle
from categories import CATEGORIES, COMMON


class AssetStudioTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.project = Path(temp.name).resolve()
        save_json(self.project / "project.maha.json", {"project_id": str(uuid4())})
        self.lib = Library(self.project)
        self.reference = self.project / "original.png"
        Image.new("RGB", (320, 320), (150, 48, 23)).save(self.reference)
        self.rows = [dict(category="prop", prompt="작은 도토리", image="original.png", count=2)]

    def ask(self, action, **fields):
        return handle(self.lib, dict(action=action, **fields), "assetcook")

    def candidate(self, score, critical=False):
        source = self.project / "mesh.glb"
        source.write_bytes(str(score).encode())
        rel, key = self.lib.cache_source(source)
        return dict(model=rel, sha256=key, score=score, eligible=score >= 80 and not critical,
                    critical=critical, status="blocked" if critical else "usable",
                    quality={"issues":[{"severity":"critical","problem":"테스트 검사 실패"}]})

    @staticmethod
    def receipt():
        return {"asset_id":str(uuid4()),"key":"c"*64,"status":"ready"}

    def test_styles_are_frozen_and_project_specific(self):
        style = dict(id="toon", name="항구 마을", palette="teal", images=["original.png"])
        selected = self.ask("save_style",style=style)["style_id"]
        self.ask("enqueue",items=self.rows)
        self.ask("save_style",style={"id":selected,"version":1,"palette":"silver"})
        with self.assertRaises(ValueError):
            self.ask("save_style",style={"id":selected,"version":1})
        self.reference.unlink()
        snapshot = Library(self.project).read()
        current = snapshot["styles"][-1]
        job = snapshot["queue"][0]
        self.assertEqual((current["palette"],current["version"]),("silver",2))
        self.assertEqual(job["style"]["palette"], "teal")
        self.assertEqual(job["style"]["version"],1)
        self.assertEqual(job["image"],job["style"]["images"][0])
        self.assertTrue(self.lib.file(job["image"]).is_file())
        self.assertEqual(snapshot["styles"][0]["version"],1)
        self.assertTrue(read_json(self.lib.store(f"styles/{selected}/1.json"))["images"])
        for category in CATEGORIES:
            for stage in ("concept","turnaround"):
                prompt = styled_prompt(job["style"],category,stage,job["prompt"],reference=True)
                self.assertIn(COMMON,prompt)
                self.assertIn("teal",prompt)
                self.assertIn(CATEGORIES[category].direction,prompt)
                if category != "character":
                    self.assertNotIn("4 heads tall",prompt)

    def test_stale_metadata_broken_requests_and_path_guards_are_atomic(self):
        self.ask("enqueue",items=self.rows)
        before = self.lib.read()
        asset = before["assets"][0]["id"]
        self.ask("edit",asset=asset,tags=["봄","봄","도토리"],name="저금통",folder="봄/소품",favorite=True)
        edited = self.lib.read()
        self.assertEqual(edited["assets"][0]["tags"],["봄","도토리"])
        for request in [dict(action="edit",asset=asset,name="누락",revision=before["revision"]),
                        dict(action="edit",asset=asset,name="다른 이름",folder="../"),
                        dict(action="enqueue",items=[*self.rows,dict(category="oops",prompt="text")]),
                        dict(action="enqueue",items=[dict(prompt="text",count=True)]),
                        dict(action="enqueue",items=[dict(prompt="text",count=100)]),
                        dict(action="enqueue",items=[dict(image=str(self.reference))]),
                        dict(action="enqueue",items=[dict(image="../original.png")]),
                        dict(action="preview_style",prompt=""),
                        dict(action="save_style",style=dict(id="toon",images=["original.png"]*4))]:
            with self.assertRaises(ValueError):
                self.ask(**request)
            self.assertEqual(self.lib.read(),edited)

    def test_worker_recovery_is_explicit_and_never_steals_a_live_worker(self):
        self.ask("enqueue",items=self.rows)
        with self.lib.worker():
            with self.lib.edit() as state:
                state.update(running=True)
                state["queue"][0]["status"] = "running"
            with self.assertRaises(BlockingIOError):
                self.ask("run")
            self.lib.recover()
            self.assertTrue(self.lib.read()["running"])
        with patch("asset_worker.Attempt.run") as run:
            self.ask("sync")
            run.assert_not_called()
        state = self.lib.read()
        self.assertFalse(state["running"])
        self.assertTrue(state["paused"])
        self.assertEqual(state["queue"][0]["status"],"pending")

    def test_best_only_after_finish_pause_resume_and_restore(self):
        self.ask("enqueue",items=self.rows)
        first = self.candidate(84)
        second = self.candidate(91)
        def pause():
            self.ask("pause")
            return first
        with patch("asset_jobs.publish_model",side_effect=lambda *a,**kw:self.receipt()) as publish:
            with patch("asset_worker.Attempt.run",side_effect=pause):
                self.ask("run")
            published = self.lib.read()
            self.assertTrue(published["paused"])
            self.assertFalse(published["assets"][0]["current"])
            publish.assert_not_called()
            with patch("asset_worker.Attempt.run",return_value=second):
                self.ask("run")
            published = self.lib.read()["assets"][0]
            self.assertEqual([v["best"] for v in published["versions"]],[False,True])
            self.assertEqual(select_version(published)["score"],91)
            self.assertEqual(publish.call_count,1)
            self.ask("activate",asset=published["id"],version=published["versions"][0]["id"])
            updated = self.lib.read()["assets"][0]
            self.assertEqual(select_version(updated)["score"],84)
            self.assertNotEqual(updated["versions"][0]["asset_id"],updated["versions"][1]["asset_id"])
            self.assertEqual(published["versions"][1],updated["versions"][1])
            with patch("asset_worker.Attempt.run",return_value=self.candidate(81)):
                self.ask("enqueue",items=[dict(asset=published["id"],prompt="변경")],start=True)
            self.assertEqual(select_version(self.lib.read()["assets"][0])["score"],84)
            self.assertEqual(publish.call_count,2)

    def test_removed_pending_member_releases_group_and_critical_cannot_publish(self):
        self.ask("enqueue",items=self.rows)
        def pause():
            self.ask("pause")
            return self.candidate(82)
        with patch("asset_jobs.publish_model",return_value=self.receipt()) as publish:
            with patch("asset_worker.Attempt.run",side_effect=pause):
                self.ask("run")
            self.ask("remove", job=self.lib.read()["queue"][1]["id"])
            self.assertEqual(publish.call_count,1)
            with patch("asset_worker.Attempt.run",return_value=self.candidate(99,critical=True)):
                reply = self.ask("enqueue",items=[dict(prompt="두 번째")],start=True)
            self.assertEqual(reply["failed"],1)
            asset = self.lib.read()["assets"][-1]
            self.assertFalse(asset["current"])
            with self.assertRaises(ValueError):
                activate(self.lib,asset,asset["versions"][0],"cook")
            self.assertEqual(publish.call_count,1)

    def test_failure_isolated_registration_retry_does_not_rerun_inference(self):
        with patch("asset_jobs.publish_model",side_effect=[RuntimeError("cook failed"),self.receipt()]) as publish:
            with patch("asset_worker.Attempt.run",side_effect=[GenerationError("provider"),self.candidate(85)]) as generate:
                result = self.ask("enqueue",items=self.rows,start=True)
                self.assertEqual(result["failed"],2)
                jobs = self.lib.read()["queue"]
                self.assertTrue(jobs[1]["publish_retry"])
                self.ask("retry",job=jobs[1]["id"],start=True)
                self.assertEqual(publish.call_count,2)
                self.assertEqual(generate.call_count,2)
        asset = self.lib.read()["assets"][0]
        self.assertEqual(len(asset["versions"]),1)
        version = select_version(asset)
        self.lib.file(version["model"]).write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError,"변경"):
            self.ask("activate",asset=asset["id"],version=version["id"])

    def test_quality_retry_uses_fresh_attempt_without_losing_the_audit(self):
        with patch("asset_worker.Attempt.run",return_value=self.candidate(74)):
            reply = self.ask("enqueue",items=[dict(prompt="oak box")],start=True)
        self.assertEqual(reply["failed"],1)
        original = self.lib.read()["queue"][0]
        before = Attempt(self.lib,original,lambda stage:None)
        before.persist()
        self.ask("retry",job=original["id"],start=False)
        retried = self.lib.read()["queue"][0]
        self.assertNotEqual(retried["seed"],original["seed"])
        self.assertNotIn("version",retried)
        self.assertNotEqual(Attempt(self.lib,retried,lambda stage:None).root,before.root)
        with patch("asset_worker.Attempt.run",return_value=self.candidate(89)), \
                patch("asset_jobs.publish_model",return_value=self.receipt()):
            self.ask("run")
        after = self.lib.read()
        self.assertTrue(before.checkpoint.exists())
        versions = after["assets"][0]["versions"]
        self.assertEqual([v["score"] for v in versions],[74,89])
        self.assertEqual(after["queue"][0]["version"],versions[1]["id"])
        self.assertEqual(versions[0]["asset_id"],"")

    def test_cached_sheet_part_repair_is_bounded_and_survives_restart(self):
        self.ask("enqueue",items=[dict(category="character",prompt="original character")])
        job = self.lib.read()["queue"][0]
        attempt = Attempt(self.lib,job,lambda stage:None)
        sheet = self.reference
        attempt.state.update(sheet="original.png",sheet_valid=digest(sheet))
        problem = {"part":"head","action":"regenerate_part","problem":"비대칭"}
        for number in range(MAX_FIXES):
            self.assertTrue(attempt.recover_model(problem,sheet))
            attempt = Attempt(self.lib,job,lambda stage:None)
            self.assertEqual(attempt.state["overrides"],{"head":job["seed"]+101*(number+1)})
            self.assertEqual(attempt.image("sheet",None),sheet)
        self.assertFalse(attempt.recover_model(problem,sheet))
        self.assertEqual(len(attempt.state["repairs"]),MAX_FIXES)

    def test_image_failure_never_reaches_modeling(self):
        self.ask("enqueue",items=[dict(image="original.png",category="character",visual=True)])
        report = dict(eligible=False,issues=[dict(severity="critical",problem="재로그인",action="review")])
        with patch("asset_generation.inspect_image",return_value=report), patch.object(Attempt,"build") as build:
            result = self.ask("run")
            self.assertEqual(result["failed"],1)
            self.assertEqual(self.lib.read()["queue"][0]["error"],"재로그인")
            build.assert_not_called()

    def test_same_mesh_retry_skips_the_server_and_rebuilds_after_an_override(self):
        self.ask("enqueue",items=[dict(category="character",prompt="spaceman")])
        job = self.lib.read()["queue"][0]
        attempt = Attempt(self.lib,job,lambda stage:None)
        mesh = attempt.root / "mesh"
        mesh.mkdir()
        (mesh / "model.glb").write_bytes(b"cache")
        save_json(mesh / "build.json", {"seed":job["seed"]})
        with patch("asset_generation.subprocess.Popen") as launch:
            proc = launch.return_value.__enter__.return_value
            proc.wait.return_value = 0
            attempt.build(self.reference)
            attempt = Attempt(self.lib,job,lambda stage:None)
            attempt.build(self.reference)
            self.assertEqual(launch.call_count,1)
            attempt.state["overrides"]["head"] = job["seed"]+101
            attempt.build(self.reference)
            self.assertEqual(launch.call_count,2)
            self.assertIn("--head-seed",launch.call_args.args[0])

    def test_worse_last_repair_is_visible_without_replacing_the_better_file(self):
        self.ask("enqueue",items=self.rows)
        attempt = Attempt(self.lib,self.lib.read()["queue"][0],lambda stage:None)
        reports = [dict(score=score,stage="model",status="repair",critical=False,
                        issues=[],renders=[f"{score}.png"],repairs=[]) for score in (71,67)]
        attempt.state.update(reports=reports,repairs=["다시 생성"])
        better = dict(quality=reports[0],score=71)
        result = attempt.finish(better)
        self.assertEqual(result["score"],71)
        self.assertEqual(result["quality"]["history"][0]["score"],67)
        self.assertEqual(result["repairs"],["다시 생성"])
        self.assertNotIn("history",better["quality"])

    def test_external_gltf_dependencies_are_immutable_and_cannot_leave_project(self):
        folder = self.project / "assets"
        folder.mkdir()
        f = folder / "mesh.bin"
        f.write_bytes(b"v1")
        source = folder / "scene.gltf"
        save_json(source,{"buffers":[{"uri":"mesh.bin"}]})
        inputs = {"source_sha256":digest(source),"dependencies":[{"path":"assets/mesh.bin","sha256":digest(f)}]}
        rel = self.lib.cache_import(source,"a"*64,inputs)
        f.write_bytes(b"v2")
        self.assertEqual(self.lib.file(rel).with_name("mesh.bin").read_bytes(),b"v1")
        with self.assertRaises(ValueError):
            self.lib.cache_import(source,"b"*64,inputs)
        inputs["dependencies"][0]["path"] = "../mesh.bin"
        with self.assertRaises(ValueError):
            self.lib.cache_import(source,"c"*64,inputs)


if __name__ == "__main__":
    unittest.main()
