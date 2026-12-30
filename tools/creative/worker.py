"""MachStudio's fixed, local production entry point. No user-provided executable or output path."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]
if __name__ == "__main__":
    sys.path.insert(0, str(ROOT))

from tools.creative import plan


def encode(value):
    return json.dumps(value, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()


def write(path, value):
    temp = path.with_suffix(".tmp")
    temp.write_bytes(encode(value))
    for retry in range(5):
        try:
            temp.replace(path)
            return
        except PermissionError:
            if retry == 4:
                raise
            time.sleep(.02)


def progress(output, text):
    write(output / "progress.json", {"message": str(text).partition("\n")[0][:180]})


def safe_source(project, info, target):
    value = Path(info["source"])
    plan.check(not value.anchor and ".." not in value.parts and ":" not in str(value)
               and value.suffix.lower() == ".glb", "프로젝트에 등록된 16관절 GLB를 선택하세요.")
    path = project / value
    plan.check(path.resolve(strict=True) == path and path.is_file() and 20 <= path.stat().st_size <= 128 * 1024**2,
               "프로젝트에 등록된 16관절 GLB를 선택하세요.")
    data = path.read_bytes()
    plan.check(hashlib.sha256(data).hexdigest() == info["source_sha256"], "원본 캐릭터가 바뀌었습니다. 다시 가져오세요.")
    # Retarget a snapshot, not a file the artist may still be editing.
    target.write_bytes(data)
    return target


def create_new(target, data):
    # Do not replace an artist's file or publish a half-written document.
    with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as tmp:
        tmp.write(data)
    try:
        os.link(tmp.name, target)
    finally:
        Path(tmp.name).unlink(missing_ok=True)


def save_effect(project, data, digest):
    plan.check(0 < len(data) <= 4 * 1024**2 and digest == hashlib.sha256(data).hexdigest(),
               "이펙트 검증 후 파일이 변경됐습니다.")
    folder = project / "assets" / "vfx"
    plan.check(folder.resolve() == folder, "이펙트 폴더에 연결된 경로를 사용할 수 없습니다.")
    folder.mkdir(parents=True, exist_ok=True)
    target = folder / (digest + ".json")
    try:
        create_new(target, data)
    except FileExistsError:
        plan.check(target.resolve() == target and target.is_file() and target.stat().st_size == len(data)
                   and target.read_bytes() == data, "동일한 해시의 이펙트 파일이 손상되었습니다.")


def provider(name, spec, folder):
    if name == "motion":
        for key in ("_source", "_take"):
            if key in spec:
                spec[key] = Path(spec[key])
    module = {"fx": plan.fx, "motion": plan.motion, "model": plan.model}[name]
    return module.generate(spec, folder, progress=lambda text: progress(folder.parent, text))


class Production:
    def __init__(self, project, cook, folder):
        self.project = project.resolve(strict=True)
        self.cook = cook.resolve(strict=True)
        self.folder = folder.resolve(strict=True)
        self.assets, self.cache, self.steps = {}, {}, []
        self.pinned = {}
        self.registry = None

    def run(self, name, spec):
        # Local geometry is determined by the numeric design, even for differently named instances.
        params = spec
        if name == "model" and spec.get("method") in ("blender", "kit"):
            params = {k: v for k, v in spec.items() if k != "prompt"}
        key = (name, json.dumps(params, sort_keys=True, allow_nan=False))
        if key in self.cache:
            return self.cache[key]
        output = self.folder / f"{len(self.steps)+1:02d}-{name}"
        output.mkdir()
        start = time.monotonic()
        progress(self.folder, {"fx": "이펙트 제작 중", "model": "3D 모델 제작 중", "motion": "동작 제작 중"}[name])
        # Providers use different import roots (both legacy pipelines have a pipeline.py).
        # A fresh interpreter also releases the provider before the next GPU-bound task.
        with (self.folder / (output.name + ".log")).open("wb") as log:
            process = subprocess.run([sys.executable, "-I", "-X", "utf8", __file__, "--output", output,
                                      "--provider", name], input=encode(spec), stdout=log, stderr=log,
                                     cwd=ROOT, timeout=3600, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        report = output / "result.json"
        plan.check(report.is_file(), f"{name} 제작기가 중단되었습니다. 환경과 작업 로그를 확인하세요.")
        result = json.loads(report.read_bytes())
        if process.returncode or not result["ok"]:
            raise ValueError(result.get("error", "제작 단계가 중단되었습니다."))
        metrics = result["result"]
        seconds = round(time.monotonic() - start, 3)
        self.steps.append(dict(tool=name, seconds=seconds,
                               method=spec.get("method") or spec.get("style"),
                               **{k: metrics[k] for k in ("triangles", "bytes", "nodes", "coverage", "dropped") if k in metrics}))
        self.cache[key] = output, metrics
        return output, metrics

    def assetcook(self, command, *args):
        run = subprocess.run([self.cook, command, "--project", self.project, *args], timeout=180,
                             capture_output=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        if run.returncode:
            raise RuntimeError("assetcook 등록 실패 · " + (run.stderr or run.stdout).decode("utf8", "replace")[-350:])
        return json.loads(run.stdout)["result"]

    def publish(self, data, digest):
        sys.path.insert(0, str(ROOT / "tools" / "character"))
        from pipeline import toon_settings, check_glb
        for folder in ("assets/generated", ".maha/assets/records"):
            path = self.project / folder
            plan.check(path.resolve() == path, "연결된 에셋 폴더에 등록할 수 없습니다.")
        if self.registry is None:
            self.registry = self.assetcook("list")
        settings = json.loads((self.project / "project.maha.json").read_bytes())
        style = "toon" if settings["bindings"]["render.style"] == "maha.render.toon" else "pbr"
        folder = self.project / "assets" / "generated"
        folder.mkdir(parents=True, exist_ok=True)
        owners = {self.project / item["source"]: item for item in self.registry}
        for path, item in owners.items():
            if (path.parent == folder and item["status"] == "ready" and item["style"] == style
                    and item["source_sha256"] == digest):
                return item
        document = check_glb(data)
        for n in range(1000):
            path = folder / (digest + (f"-restored-{n}" if n else "") + ".glb")
            variants = path.with_suffix(".variants.json")
            if path not in owners and not os.path.lexists(path) and not os.path.lexists(variants):
                break
        else:
            raise ValueError("새 에셋을 등록할 경로가 부족합니다.")
        create_new(path, data)
        # Never recook a live ID, even if another editor registered this source after list().
        args = ["--source", path.relative_to(self.project).as_posix(), "--initial-id", str(uuid.uuid4()), "--style", style]
        if style == "toon":
            create_new(variants, encode(toon_settings(document)))
            args.extend(["--variants", variants.relative_to(self.project).as_posix()])
        return self.assetcook("cook", *args)

    def register(self, source):
        data = source.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        if digest in self.assets:
            return self.assets[digest]
        receipt = self.publish(data, digest)
        plan.check(receipt["status"] == "ready" and plan.asset_id(receipt["asset_id"]), "모델 등록을 확인하세요.")
        self.assets[digest] = receipt["asset_id"]
        self.pinned[receipt["asset_id"]] = receipt["key"]
        return receipt["asset_id"]

    def produce(self, request):
        progress(self.folder, "제작 계획과 입력 검토 중")
        recipe = plan.validate(request["recipe"])
        write(self.folder / "recipe.json", recipe)
        avatar, weapon, motion = recipe["avatar"], recipe["weapon"], recipe["motion"]
        if motion and motion.get("take"):
            take = self.folder / "take.pose.json"
            clip = self.folder / "take.mp4"
            source = clip if clip.is_file() else take
            limit = 32 if source == clip else 4
            plan.check(source.is_file() and source.stat().st_size <= limit * 1024**2 and
                       hashlib.sha256(source.read_bytes()).hexdigest() == motion["take"]["sha256"],
                       "캡처를 다시 선택하세요. 파일이 변경되었습니다.")
            if source == clip:
                from tools.creative import video
                start = time.monotonic()
                progress(self.folder, "영상에서 관절 동작 추출 중")
                stats = video.convert(clip, take, progress=lambda text: progress(self.folder, text))
                self.steps.append(dict(tool="video", method="mediapipe", seconds=round(time.monotonic() - start, 3),
                                       **{k: stats[k] for k in ("source_frames", "detected_frames", "frames", "warnings")}))
            plan.motion.read_take(take)
        original = avatar if isinstance(avatar, str) else request["current"]
        animated, palette = None, {}
        if isinstance(avatar, dict) and avatar["method"] == "atlas":
            palette = {k: avatar[k] for k in plan.PALETTE if k in avatar}
        elif isinstance(avatar, dict):
            animated = self.run("model", avatar)[0] / "model.glb"
        elif motion and original != plan.ARENA:
            animated = safe_source(self.project, request["rig_source"], self.folder / "registered.glb")

        binding = None
        if motion:
            spec = dict(motion)
            if spec.get("take"):
                spec["_slot"] = spec.pop("take")["slot"]
                spec["_take"] = str(take)
            if animated:
                spec["_source"] = str(animated)
            if palette:
                spec["_palette"] = palette
            output, metrics = self.run("motion", spec)
            animated = output / "model.glb"
            binding = {k: metrics[k] for k in ("hand_joint", "grip")}
        held = self.run("model", weapon)[0] / "model.glb" if isinstance(weapon, dict) else None
        props = [self.run("model", p["model"])[0] / "model.glb" for p in recipe["props"]]
        effects, documents = [], {}
        for item in recipe["effects"]:
            trigger = item["trigger"]
            event = trigger if trigger == "startup" else "player_" + trigger
            if item["style"] == "remove":
                effects.append({"trigger": event})
                continue
            spec = dict(item, trigger="attack_started" if trigger == "slash" else trigger)
            output, metrics = self.run("fx", spec)
            digest = metrics["sha256"]
            documents[digest] = output / "effect.json"
            effects.append(dict(metrics["binding"], trigger=event, id="mach_" + event, sha256=digest, enabled=True))

        # Only immutable library entries are published here. The journal owns every live binding.
        progress(self.folder, "검수한 모델과 이펙트 등록 중")
        for digest, path in documents.items():
            save_effect(self.project, path.read_bytes(), digest)
        return dict(avatar=self.register(animated) if animated else avatar,
                    weapon=self.register(held) if held else weapon, motion=binding,
                    props=[self.register(p) for p in props], effects=effects, steps=self.steps, recipe=recipe, pins=self.pinned)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--provider", choices=("fx", "model", "motion"))
    parser.add_argument("--project", type=Path)
    parser.add_argument("--assetcook", type=Path)
    args = parser.parse_args()
    try:
        request = json.loads(sys.stdin.buffer.read(131073))
        if args.provider:
            result = provider(args.provider, request, args.output)
        else:
            result = Production(args.project, args.assetcook, args.output).produce(request)
        write(args.output / "result.json", {"ok": True, "result": result})
        return 0
    except Exception as exc:
        if isinstance(exc, (ValueError, RuntimeError, FileNotFoundError)):
            reason = str(exc).strip().replace("\n", " ")[:480]
        elif isinstance(exc, subprocess.TimeoutExpired):
            reason = "제작 시간 제한을 초과했습니다."
        else:
            reason = "제작 환경과 작업 폴더를 확인하세요. " + type(exc).__name__
        write(args.output / "result.json", {"ok": False, "error": reason})
        return 1


if __name__ == "__main__":
    sys.exit(main())
