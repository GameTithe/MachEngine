"""A resumable attempt: art gates, serialized reconstruction and bounded recovery."""
from copy import deepcopy
from pathlib import Path
import re
import shutil
import subprocess
import sys

from asset_library import atomic, digest, lookup, read_json, save_json
from asset_styles import styled_prompt
from categories import CATEGORIES, PARTS
from codex_art import generate
from pipeline import check_glb, verify_export
from quality import inspect_image, inspect_model


MAX_FIXES = 2


class GenerationError(RuntimeError):
    pass


class RejectedArt(GenerationError):
    """The cached image itself is the rejected input, not a transport failure."""


def issue(report):
    errors = [item for item in report["issues"] if item["severity"] != "info"]
    return next((item for item in errors if item["severity"] == "critical"),
                errors[0] if errors else {"problem": "형상과 색상을 확인하세요.", "action": "regenerate"})


class Attempt:
    def __init__(self, library, job, notify):
        self.library, self.job, self.notify = library, job, notify
        self.category = job["category"]
        self.style = job["style"]
        self.root = library.store("jobs/" + job.get("run_id", job["id"]))
        self.root.mkdir(exist_ok=True, parents=True)
        self.checkpoint = self.root / "attempt.json"
        self.state = (read_json(self.checkpoint) if self.checkpoint.exists() else
                      dict(seed=job["seed"], overrides={}, details={}, repairs=[], reports=[]))
        self.limit = MAX_FIXES if job["repair"] else 0
        self.label = " · 로컬 및 GPT" if job["visual"] else " · 로컬"

    def persist(self):
        save_json(self.checkpoint, self.state)

    def path(self, key):
        return self.library.file(self.state[key]) if self.state.get(key) else None

    def repair(self, label):
        if len(self.state["repairs"]) >= self.limit:
            return False
        self.state["repairs"].append(label)
        self.notify(f"자동 복구 {len(self.state['repairs'])}/{self.limit} · {label}")
        return True

    def art(self, stage, reference=None, correction="", part=None):
        links = [self.library.file(path) for path in self.style["images"]]
        prompt = styled_prompt(self.style, self.category, stage, self.job["prompt"],
                               part=part, reference=reference is not None, correction=correction)
        stem = f"{part or stage}-{len(self.state['repairs'])}"
        target = self.root / (stem + ".png")
        if not target.exists():
            save_json(self.root / (stem + ".json"),
                      dict(prompt=prompt, provider="codex", style=self.style["id"],
                           reference=self.library.relative(reference) if reference else ""))
            atomic(target, generate(prompt, reference, style_images=links))
        return target

    def image(self, key, reference):
        sheet = key == "sheet"
        source = self.path(key)
        if source and self.state.get(key+"_valid") == digest(source):
            return source
        stage = "turnaround" if sheet else "concept"
        if not source:
            if not sheet and reference and not self.job["prompt"]:
                source = reference
            else:
                self.notify("4면도 생성" if sheet else "원화 생성")
                source = self.art(stage, reference, correction=self.state.get("correction", ""))
        while True:
            self.state[key] = self.library.relative(source)
            self.persist()
            self.notify(("4면도 검사" if sheet else "원화 검사") + self.label)
            report = inspect_image(source, self.category, turnaround=sheet,
                                   reference=reference if source != reference else None,
                                   visual=self.job["visual"], expected_prompt=self.job["prompt"], style=self.style)
            self.state["reports"].append(report)
            self.persist()
            if report["eligible"]:
                self.state[key+"_valid"] = digest(source)
                self.persist()
                return source
            problem = issue(report)
            if problem["action"] == "review":
                raise GenerationError(problem["problem"])
            if not self.repair("4면도 재생성" if sheet else "원화 수정"):
                raise RejectedArt(problem["problem"])
            source = self.art(stage, reference if sheet else source, correction=problem["problem"])

    def build(self, sheet):
        mesh = self.root / "mesh"
        source = mesh / "model.glb"
        manifest = mesh / "build.json"
        inputs = dict(category=self.category, seed=self.state["seed"], sheet=digest(sheet),
                      overrides=self.state["overrides"].copy(),
                      details={k: digest(self.library.file(v)) for k, v in self.state["details"].items()})
        cached = self.state.get("built", {})
        if (cached.get("inputs") == inputs and source.is_file() and manifest.is_file()
                and cached.get("model") == digest(source) and cached.get("manifest") == digest(manifest)):
            return source, read_json(manifest)
        args = [sys.executable, "-X", "utf8", "-u", Path(__file__).with_name("pipeline.py"),
                "build", "--auto-runtime", "--approve", "--category", self.category,
                "--job", mesh, "--sheet", sheet, "--seed", str(self.state["seed"]), "--retry"]
        if CATEGORIES[self.category].humanoid:
            args += ["--quality", "ultra" if "hands" in self.state["details"] else "high", "--rig"]
            for key, value in self.state["overrides"].items():
                args += ["--"+key+"-seed", str(value)]
            for key, value in self.state["details"].items():
                args += ["--"+key+"-sheet", self.library.file(value)]
        self.notify("3D 모델 생성")
        with (self.root / "model.log").open("ab") as log:
            with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)) as proc:
                error = ""
                for line in proc.stdout:
                    log.write(line)
                    log.flush()
                    text = line.decode("utf8", "replace").strip()
                    if text:
                        error = text
                    if text.startswith("Generating "):
                        part = text.removeprefix("Generating ").strip()
                        name = {"head":"머리", "upper":"상체", "lower":"하체", "hands":"손",
                                "hair":"머리카락", "body":"전신"}.get(part, CATEGORIES[self.category].label)
                        self.notify("3D · " + name + " 생성")
                    elif text.startswith(("로컬 3D 서버", "다른 모델링 작업")):
                        self.notify("3D · " + text[:96])
                if proc.wait():
                    raise GenerationError(error[:400] or "모델 생성 실패")
        self.state["built"] = dict(inputs=inputs, model=digest(source), manifest=digest(manifest))
        self.persist()
        return source, read_json(manifest)

    def recover_model(self, problem, sheet, *, detail=False):
        if problem["action"] == "review":
            return False
        part = problem.get("part", "body")
        if (CATEGORIES[self.category].humanoid and part in PARTS and part != "hair"
                and problem["action"] == "regenerate_part"):
            if not self.repair(f"{part} 부위 교체"):
                return False
            self.state["overrides"][part] = self.state["seed"] + 101 * len(self.state["repairs"])
            if detail or part == "hands":
                reference = self.art("detail", sheet, correction=problem["problem"], part=part)
                report = inspect_image(reference, self.category, turnaround=True, visual=False)
                self.state["reports"].append(report)
                if not report["eligible"]:
                    raise RejectedArt(issue(report)["problem"])
                self.state["details"][part] = self.library.relative(reference)
        else:
            if not self.repair("4면도와 모델 재생성"):
                return False
            self.state.update(seed=self.state["seed"] + 101, overrides={}, details={},
                              correction=problem["problem"])
            self.state.pop("sheet", None)
            self.state.pop("sheet_valid", None)
        self.persist()
        return True

    def assess(self, model, concept, sheet, build, preview=None):
        self.notify("메시 검사 및 6면 렌더링" + self.label)
        category = self.category
        report = inspect_model(model, category, workdir=self.root, blender="blender",
                               reference=concept, visual=self.job["visual"], repair=self.job["repair"],
                               triangles=build.get("triangles"), rig=build.get("rig"),
                               expected_prompt=self.job["prompt"], style=self.style)
        chosen = Path(report.pop("model_path"))
        report["renders"] = [self.library.relative(Path(path)) for path in report["renders"]]
        self.state["reports"].append(report)
        self.persist()
        if not report["renders"]:
            raise GenerationError(issue(report)["problem"])
        path, key = self.library.cache_source(chosen)
        if preview and preview.exists() and not report["repairs"]:
            display = self.root / ("preview-" + key[:16] + ".png")
            shutil.copyfile(preview, display)
        else:
            display = self.library.file(report["renders"][0])
        quality = deepcopy(report)
        quality["images"] = [r for r in self.state["reports"] if r["stage"] != "model"]
        return dict(model=path, sha256=key, preview=self.library.relative(display),
                    thumbnail=self.library.thumbnail(display), quality=quality, eligible=report["eligible"],
                    score=report["score"], status=report["status"], critical=report["critical"],
                    repairs=self.state["repairs"] + report["repairs"],
                    concept=self.library.relative(concept) if concept else "",
                    sheet=self.library.relative(sheet) if sheet else "",
                    seed=build.get("seed", self.state["seed"]), texture=build.get("texture", 0),
                    triangles=verify_export(check_glb(chosen.read_bytes()), False),
                    rig=bool(build.get("rig")), generator=build.get("model", "AssetDB"),
                    piece_seeds=build.get("piece_seeds", {}), resolution=build.get("resolution", 0),
                    history=self.library.relative(self.checkpoint))

    def finish(self, best, failure=""):
        # Show the best candidate even when the last repair made it worse.
        # Never rewrite the audit of the GLB that won this attempt.
        result = deepcopy(best)
        result["repairs"] = self.state["repairs"] + best["quality"]["repairs"]
        if failure:
            result["repairs"].append("이전 후보 유지 · " + failure[:160])
        result["quality"]["history"] = [
            {key: report[key] for key in ("score","status","critical","issues","renders")}
            for report in self.state["reports"] if report["stage"] == "model"
            and report.get("renders") != best["quality"]["renders"]]
        return result

    def validate(self):
        asset = lookup(self.library.read()["assets"], self.job["asset"])
        prior = lookup(asset["versions"], self.job["parent"])
        source = self.library.file(prior["model"])
        if digest(source) != prior["sha256"]:
            raise GenerationError("모델이 변경되었습니다. 먼저 라이브러리를 동기화하세요.")
        def ref(key):
            return self.library.file(prior[key]) if prior[key] else None
        return self.assess(source, ref("concept") or ref("image"), ref("sheet"),
                           dict(seed=prior["seed"], texture=prior["texture"], rig=prior.get("rig"),
                                piece_seeds=prior.get("piece_seeds", {}), model=prior.get("generator", "AssetDB"),
                                resolution=prior.get("resolution", 0)))

    def run(self):
        if self.job["kind"] == "validate":
            return self.validate()
        if self.job["kind"] == "style":
            self.notify("스타일 테스트 이미지 생성")
            return self.library.relative(self.art("concept"))
        image = self.library.file(self.job["image"]) if self.job["image"] else None
        concept = self.image("concept", image)
        # Retain every audited candidate locally. Only expose the best result of
        # this attempt for ranking against the other attempts in the same group.
        best = self.state.get("best")
        while True:
            try:
                sheet = self.image("sheet", concept)
                try:
                    model, build = self.build(sheet)
                except GenerationError as error:
                    uv = re.search(r"Review (\w+) sheet before rebuilding", str(error))
                    message = str(error)
                    if uv:
                        problem = dict(part=uv[1], problem=message, action="regenerate_part")
                    elif any(s in message for s in ("Neck not visible", "view", "four-view", "transparent")):
                        problem = dict(part="sheet", problem=message, action="regenerate_sheet")
                    else:
                        raise
                    if not self.recover_model(problem, sheet):
                        raise
                    continue
                result = self.assess(model, concept, sheet, build, model.with_name("preview.png"))
                self.state.setdefault("candidates", []).append(result)
                def rank(candidate):
                    return candidate["eligible"], not candidate["critical"], candidate["score"]
                if best is None or rank(result) >= rank(best):
                    self.state["best"] = best = result
                self.persist()
                if result["eligible"] or not self.recover_model(issue(result["quality"]), sheet, detail=True):
                    return self.finish(best)
            except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
                if best is None:
                    raise
                return self.finish(best, str(error))
