"""Queue and provenance faults. Native integration is tested by studio_asset_studio.mjs."""
from datetime import datetime, timezone
from pathlib import Path
import tempfile
import sys
import unittest
from unittest.mock import patch
from uuid import uuid4

from PIL import Image

from asset_generation import Attempt, GenerationError, MAX_FIXES
from asset_jobs import activate
from asset_library import Library, digest, new_asset, read_json, save_json, select_version, version_record
from asset_styles import styled_prompt
from asset_worker import handle, main, studio_channel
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

    def test_changed_queue_does_not_run_items_absent_from_the_reviewed_snapshot(self):
        self.ask("enqueue",items=self.rows)
        shown = self.lib.read()["revision"]
        self.ask("enqueue",items=[dict(prompt="later")])
        after = self.lib.read()
        with patch("asset_worker.Attempt.run") as run:
            with self.assertRaisesRegex(ValueError,"목록이 변경"):
                self.ask("run",revision=shown)
            run.assert_not_called()
        self.assertEqual(self.lib.read(),after)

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

    def test_publish_failure_belongs_to_winner_not_last_failed_attempt(self):
        with patch("asset_jobs.publish_model",side_effect=[OSError("cook failed"),self.receipt()]) as cook, \
                patch("asset_worker.Attempt.run",side_effect=[self.candidate(91),GenerationError("provider")]) as run:
            result = self.ask("enqueue",items=self.rows,start=True)
            self.assertEqual(result["failed"],2)
            first, last = self.lib.read()["queue"]
            self.assertTrue(first["publish_retry"])
            self.assertFalse(last.get("publish_retry",False))
            self.assertEqual(last["error"],"provider")
            self.ask("retry",job=first["id"],start=True)
            self.assertEqual((run.call_count,cook.call_count),(2,2))
        saved = self.lib.read()
        self.assertEqual([j["status"] for j in saved["queue"]],["done","failed"])
        self.assertEqual(saved["assets"][0]["current"],first["version"])

    def test_interrupted_cook_reattaches_receipt_without_regeneration(self):
        candidate = self.candidate(91)
        record = dict(self.receipt(),source="assets/generated/"+candidate["sha256"]+".glb")
        asset_id = record["asset_id"]

        def interrupt(*args, **kwargs):
            cached = self.lib.read()
            self.assertTrue(cached["queue"][0]["publish_retry"])
            self.assertTrue(cached["assets"][0]["versions"][0]["pending_import"])
            path = self.lib.file(record["source"])
            path.parent.mkdir(parents=True)
            path.write_bytes(self.lib.file(candidate["model"]).read_bytes())
            save_json(self.lib.file(".maha/assets/records/"+asset_id+".json"),record)
            raise KeyboardInterrupt

        with patch("asset_worker.Attempt.run",return_value=candidate) as generate, \
                patch("asset_jobs.publish_model",side_effect=interrupt) as publish:
            with self.assertRaises(KeyboardInterrupt):
                self.ask("enqueue",items=[dict(prompt="oak")],start=True)
            with patch("asset_thumbnail.import_info",return_value=dict(candidate,category="prop")):
                self.ask("sync")
            self.ask("run")
            self.assertEqual((generate.call_count,publish.call_count),(1,1))
        saved = self.lib.read()
        self.assertEqual(len(saved["assets"]),1)
        self.assertEqual(len(saved["assets"][0]["versions"]),1)
        self.assertEqual(select_version(saved["assets"][0])["asset_id"],asset_id)
        self.assertEqual(saved["queue"][0]["status"],"done")

    def test_reimport_updates_shared_bindings_without_changing_an_unrelated_default(self):
        first = self.candidate(85)
        updated = self.candidate(89)
        other = self.candidate(92)
        record = dict(self.receipt(), source="assets/replaced.glb")
        shared = record["asset_id"]
        source = self.lib.file(record["source"])
        source.parent.mkdir(parents=True)
        source.write_bytes(self.lib.file(updated["model"]).read_bytes())
        save_json(self.lib.file(".maha/assets/records/"+shared+".json"),record)
        with self.lib.edit() as state:
            for n in range(2):
                asset = new_asset("prop",f"Oak {n}")
                asset["versions"].append(version_record(asset,asset_id=shared,key="b"*64,**first))
                if n == 0:
                    asset["versions"].append(version_record(asset,**other))
                asset["current"] = asset["versions"][-1]["id"]
                state["assets"].append(asset)
            kept = state["assets"][0]["current"]
        with patch("asset_thumbnail.import_info",return_value=dict(updated,category="prop",dependencies=[])):
            self.ask("sync")
        a, b = self.lib.read()["assets"]
        for parent in (a,b):
            old, new = parent["versions"][0], parent["versions"][-1]
            self.assertTrue(old["stale"])
            self.assertFalse(old["asset_id"])
            self.assertEqual(new["asset_id"],shared)
            self.assertEqual(new["sha256"],updated["sha256"])
        self.assertEqual(a["current"],kept)
        self.assertEqual(b["current"],b["versions"][-1]["id"])

    def test_review_never_selects_and_explicit_empty_fields_stay_empty(self):
        with patch("asset_worker.Attempt.run",side_effect=[self.candidate(83),self.candidate(96)]), \
                patch("asset_jobs.publish_model",return_value=self.receipt()) as cook:
            self.ask("enqueue",items=[dict(self.rows[0],count=1)],start=True)
            asset = self.lib.read()["assets"][0]
            args = dict(asset=asset["id"],version=asset["current"])
            self.ask("validate",**args,repair=False,visual=False)
            after = self.lib.read()["assets"][0]
            self.assertEqual(cook.call_count,1)
            self.assertEqual(after["current"],asset["current"])
            self.assertFalse(after["versions"][-1]["asset_id"])
            self.ask("enqueue",items=[dict(**args,variation=True,prompt=""),
                                      dict(**args,variation=True,image="")])
        queue = self.lib.read()["queue"]
        self.assertEqual(queue[-2]["prompt"],"")
        self.assertTrue(queue[-2]["image"])
        self.assertEqual(queue[-1]["image"],"")
        self.assertEqual(queue[-1]["prompt"],self.rows[0]["prompt"])

    def test_ipc_receipts_are_final_and_owned_requests_are_released(self):
        folder = Path(tempfile.gettempdir())/("MachAssets-"+str(uuid4()))
        folder.mkdir()
        request, reply = folder/"request.json", folder/"reply.json"
        argv = ["asset_worker","--project",str(self.project),"--assetcook","cook",
                "--request",str(request),"--response",str(reply),"--studio-ipc"]
        with self.assertRaises(ValueError):
            studio_channel(self.project/"request.json",self.project/"reply.json")
        with patch.object(sys,"argv",argv):
            save_json(request,dict(action="sync"))
            self.assertEqual(main(),0)
            self.assertFalse(request.exists())
            self.assertTrue(read_json(reply)["final"])
            (folder/"detached").touch()
            save_json(request,dict(action="sync"))
            self.assertEqual(main(),0)
            self.assertFalse(folder.exists())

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

    def test_rejected_art_is_visible_during_review_and_survives_fresh_retry(self):
        self.ask("enqueue", items=[dict(category="weapon", prompt="기본칼")])
        scores = iter([84, 83, 83, 72])
        observations = []

        def inspect(source, *_args, **_kwargs):
            current = Library(self.project).read()["queue"][0]
            observations.append((current["status"], current["artifacts"][-1], self.lib.relative(source)))
            return dict(stage="image", eligible=False, score=next(scores),
                        issues=[dict(severity="critical", problem="발광", action="revise_image")])

        with patch("asset_generation.generate", return_value=self.reference.read_bytes()), \
                patch("asset_generation.inspect_image", side_effect=inspect), \
                patch.object(Attempt, "build") as build:
            self.assertEqual(self.ask("run")["failed"], 1)
            state = self.lib.read()
            job = state["queue"][0]
            self.assertEqual(job["status"], "failed")
            self.assertEqual(state["assets"][0]["versions"], [])
            self.assertEqual([a["score"] for a in job["artifacts"]], [84, 83, 83])
            self.assertFalse(any(a["eligible"] for a in job["artifacts"]))
            self.ask("retry", job=job["id"])
            self.assertEqual(self.lib.read()["queue"][0]["artifacts"], job["artifacts"])
            with patch("asset_generation.MAX_FIXES", 0):
                self.assertEqual(self.ask("run")["failed"], 1)
            build.assert_not_called()
        self.assertEqual(len(observations), 4)
        for status, item, source in observations:
            self.assertEqual(status, "running")
            self.assertRegex(item.pop("generated_at"), r"T[0-9:]{8}[.]\d{3}[+]00:00$")
            self.assertEqual(item, dict(image=source, score=-1, eligible=False, stage="concept"))
            self.assertTrue(self.lib.file(source).is_file())
        images = self.lib.read()["queue"][0]["artifacts"]
        self.assertEqual([a["score"] for a in images], [84, 83, 83, 72])
        self.assertEqual(len({a["image"] for a in images}), 4)

    def test_sync_backfills_legacy_checks_without_replaying_jobs(self):
        self.ask("enqueue", items=[dict(category="character", prompt="시안")])
        with self.lib.edit() as state:
            job = state["queue"][0]
            job.pop("artifacts")
            job.update(status="failed", error="미통과", regenerate=True)
        root = self.lib.store("jobs/" + job["id"])
        root.mkdir(parents=True)
        names = ["concept-0.png", "concept-1.png", "turnaround-1.png", "hands-2.png"]
        for name in [*reversed(names), "extra.png", "preview-12.png"]:
            (root / name).write_bytes(self.reference.read_bytes())
        reports = [dict(stage=t, score=score, eligible=ok) for t, score, ok in [
            ("image", 84, False), ("image", 90, True), ("sheet", 88, True), ("model", 75, False)]]
        save_json(root / "attempt.json", {"reports": reports, "concept": "../invalid.png"})
        with patch("asset_worker.Attempt.run") as run:
            self.ask("sync")
            self.ask("sync")
            run.assert_not_called()
        row = self.lib.read()["queue"][0]
        self.assertEqual(row["status"], "failed")
        self.assertEqual(row["error"], "미통과")
        self.assertEqual([Path(a["image"]).name for a in row["artifacts"]], names)
        self.assertEqual([a["stage"] for a in row["artifacts"]], ["concept", "concept", "sheet", "detail"])
        self.assertEqual([a["score"] for a in row["artifacts"]], [84, 90, 88, -1])
        self.assertEqual([a["eligible"] for a in row["artifacts"]], [False, True, True, False])
        self.assertEqual(read_json(root / "attempt.json")["reports"], reports)

    def test_interrupted_png_without_report_survives_reopen(self):
        self.ask("enqueue", items=[dict(category="prop", prompt="소품")])
        with self.lib.edit() as state:
            job = state["queue"][0]
            job["status"] = "running"
            state["running"] = True
        folder = self.lib.store("jobs/" + job["id"])
        folder.mkdir(parents=True)
        (folder / "concept-0.png").write_bytes(self.reference.read_bytes())
        (folder / "attempt.json").write_bytes(b"{")
        self.ask("sync")
        restored = self.lib.read()["queue"][0]
        self.assertEqual(restored["status"], "pending")
        created = datetime.fromtimestamp((folder / "concept-0.png").stat().st_mtime, timezone.utc)
        self.assertEqual(restored["artifacts"], [dict(stage="concept", score=-1, eligible=False,
                         generated_at=created.isoformat(timespec="milliseconds"),
                         image=self.lib.relative(folder / "concept-0.png"))])

    def test_interrupted_recheck_keeps_review_and_image_creation_time(self):
        self.ask("enqueue", items=[dict(category="prop", prompt="maple")])
        job = self.lib.read()["queue"][0]
        fail = dict(stage="image", eligible=False, score=83,
                    issues=[dict(severity="critical", problem="연결", action="review")])
        passed = dict(stage="image", eligible=True, score=95, issues=[])
        sheet = dict(stage="sheet", eligible=True, score=98, issues=[])
        with patch("asset_generation.generate", return_value=self.reference.read_bytes()), \
                patch("asset_generation.inspect_image", side_effect=[fail, passed, sheet]), \
                patch.object(Attempt, "build", side_effect=KeyboardInterrupt):
            self.assertEqual(self.ask("run")["failed"], 1)
            first = self.lib.read()["queue"][0]["artifacts"][0]
            self.ask("retry", job=job["id"])
            with self.assertRaises(KeyboardInterrupt):
                self.ask("run")
        row = self.lib.read()["queue"][0]
        concept, views = row["artifacts"]
        self.assertEqual(first["generated_at"], concept["generated_at"])
        self.assertEqual(concept["score"], 95)
        self.assertTrue(concept["eligible"])
        checkpoint = self.lib.store("jobs/" + job["id"] + "/attempt.json")
        audit = read_json(checkpoint)
        self.assertEqual([r["artifact_image"] for r in audit["reports"]],
                         [concept["image"], concept["image"], views["image"]])
        # Recover both the old pathless format and a crash before the index was published.
        for legacy in (True, False):
            with self.subTest(legacy=legacy):
                if legacy:
                    save_json(checkpoint, dict(audit, reports=[fail, passed, sheet]))
                else:
                    save_json(checkpoint, audit)
                with self.lib.edit() as state:
                    state["running"] = True
                    current = state["queue"][0]
                    current["status"] = "running"
                    if not legacy:
                        current["artifacts"] = [first]
                self.ask("sync")
                restored = self.lib.read()["queue"][0]["artifacts"]
                self.assertEqual(restored[0], concept)
                self.assertEqual(restored[1]["score"], 98)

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
