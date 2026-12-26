"""Stable logical assets, immutable candidates and a project-scoped editor index.

AssetDB remains authoritative for cooked IDs. Selection changes which candidate gets
placed next, never overwrites a source bound to existing scene entities.
"""
from contextlib import contextmanager
from copy import deepcopy
from datetime import datetime, timezone
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import tempfile
import time
from uuid import UUID, uuid4

from PIL import Image, ImageOps

from categories import CATEGORIES, PARTS
from asset_styles import PRESETS, cleaned, lookup


ROOT = ".maha/studio"
VERSION = 1


def timestamp():
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024*1024), b""):
            result.update(block)
    return result.hexdigest()


def read_json(path):
    with path.open(encoding="utf-8-sig") as stream:
        return json.load(stream)


def atomic(path, data):
    path.parent.mkdir(exist_ok=True, parents=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as stream:
        tmp = Path(stream.name)
        try:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        except Exception:
            stream.close()
            tmp.unlink(missing_ok=True)
            raise
    try:
        for retry in range(20):
            try:
                tmp.replace(path)
                return
            except PermissionError:
                if retry == 19:
                    raise
                time.sleep(.025)
    finally:
        tmp.unlink(missing_ok=True)


def save_json(path, data):
    atomic(path, json.dumps(data, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode())


def safe_child(root, relative):
    if not isinstance(relative, str) or not relative or ":" in relative or "\x00" in relative:
        raise ValueError("프로젝트 상대 경로가 필요합니다.")
    path = Path(relative)
    if path.anchor or ".." in path.parts:
        raise ValueError("프로젝트 밖의 경로입니다.")
    target = (root / path).resolve()
    if not target.is_relative_to(root) or target == root:
        raise ValueError("프로젝트 밖의 파일은 사용할 수 없습니다.")
    return target


@contextmanager
def exclusive(path, timeout=0):
    """The OS drops the lock on process exit, including abnormal worker shutdown."""
    with path.open("a+b") as handle:
        deadline = time.monotonic() + timeout
        while True:
            try:
                if os.name == "nt":
                    import msvcrt
                    handle.seek(0)
                    msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError as exc:
                if time.monotonic() >= deadline:
                    raise BlockingIOError("다른 작업이 이 모델 라이브러리를 사용 중입니다.") from exc
                time.sleep(.05)
        yield


def record_artifact(job, image, stage, report=None, *, generated_at=None):
    # A failed review must not hide the image or create an unverified model version.
    items = job.setdefault("artifacts", [])
    item = next((a for a in items if a["image"] == image), None)
    if item is None:
        item = dict(image=image, stage=stage, score=-1, eligible=False)
        items.append(item)
    if not item.get("generated_at"):
        item["generated_at"] = generated_at or timestamp()
    if report:
        score = report.get("score")
        item.update(score=score if type(score) is int and 0 <= score <= 100 else -1,
                    eligible=report.get("eligible") is True)


def new_asset(category, name, folder=""):
    if category not in CATEGORIES:
        raise ValueError("알 수 없는 모델 카테고리입니다.")
    return dict(id=uuid4().hex, category=category, name=cleaned(name, 120, required=True),
                folder=folder, tags=[], favorite=False, updated=timestamp(), current="", versions=[])


def version_record(asset, **fields):
    value = dict(id=uuid4().hex, number=len(asset["versions"])+1, created=timestamp(),
                 asset_id="", model="", thumbnail="", preview="", concept="", sheet="", image="",
                 prompt="", seed=0, style={}, triangles=0, texture=0, score=-1, status="unrated",
                 eligible=False, critical=False, quality={}, repairs=[], group="", attempt=1, count=1, best=False)
    value.update(fields)
    return value


def select_version(asset, version_id=""):
    if not asset["versions"]:
        raise ValueError("아직 생성된 버전이 없습니다.")
    return lookup(asset["versions"], version_id or asset["current"] or asset["versions"][-1]["id"])


def edit_asset(asset, command):
    if "name" in command:
        asset["name"] = cleaned(command["name"], 120, required=True)
    if "folder" in command:
        folder = cleaned(command["folder"], 180).replace("\\", "/").strip("/")
        if folder and any(part in ("", ".", "..") for part in folder.split("/")):
            raise ValueError("폴더 이름을 확인하세요.")
        asset["folder"] = folder
    if "favorite" in command:
        if type(command["favorite"]) is not bool:
            raise ValueError("즐겨찾기 값을 확인하세요.")
        asset["favorite"] = command["favorite"]
    if "tags" in command:
        tags = command["tags"]
        if not isinstance(tags, list) or len(tags) > 32:
            raise ValueError("태그는 최대 32개까지 가능합니다.")
        asset["tags"] = list(dict.fromkeys(cleaned(t, 48, required=True) for t in tags))
    asset["updated"] = timestamp()


def blank(project_id):
    return dict(schema_version=VERSION, project_id=project_id, revision=0, running=False, paused=False,
                active_style="toon", styles=deepcopy(PRESETS), assets=[], queue=[], style_preview="",
                message="", error="", categories=[
                    dict(id=k, label=v.label, hint=v.hint) for k, v in CATEGORIES.items()])


class Library:
    def __init__(self, project, *, external=False):
        self.project = Path(project).resolve(strict=True)
        manifest = read_json(safe_child(self.project, "project.maha.json"))
        self.project_id = str(UUID(manifest["project_id"]))
        self.root = safe_child(self.project, ROOT)
        self.root.mkdir(parents=True, exist_ok=True)
        self.index = self.store("library.json")
        self.external = external

    def file(self, value):
        return safe_child(self.project, value)

    def store(self, relative):
        return safe_child(self.root, str(relative))

    def relative(self, path):
        return path.resolve().relative_to(self.project).as_posix()

    def write_record(self, relative, value):
        path = self.store(relative)
        save_json(path, value)
        return self.relative(path)

    def read(self):
        if not self.index.exists():
            return blank(self.project_id)
        state = read_json(self.index)
        if state["schema_version"] != VERSION or state["project_id"] != self.project_id:
            raise ValueError("라이브러리 버전 또는 프로젝트 ID가 일치하지 않습니다.")
        if not all(isinstance(state[key], list) for key in ("styles", "assets", "queue")):
            raise ValueError("잘못된 에셋 목록입니다.")
        # IDs become directory names and command arguments during recovery.
        for item in state["queue"]:
            if (not re.fullmatch("[a-f0-9]{32}", item["id"]) or item["category"] not in CATEGORIES
                    or not re.fullmatch("[a-f0-9]{32}", item.get("run_id", item["id"]))):
                raise ValueError("잘못된 생성 작업입니다.")
        return state

    @contextmanager
    def edit(self):
        with exclusive(self.store("index.lock"), 15):
            state = self.read()
            yield state
            self.savepoint(state)

    def savepoint(self, state):
        """Commit the current checkpoint under the lock held by edit()."""
        state["revision"] += 1
        save_json(self.index, state)

    def worker(self):
        return exclusive(self.store("worker.lock"))

    def recover(self):
        """Do not re-send prompts on startup. Let the user resume interrupted work."""
        if not self.read()["running"]:
            return
        try:
            with self.worker(), self.edit() as state:
                if state["running"]:
                    for job in state["queue"]:
                        if job["status"] == "running":
                            self.restore_artifacts(job, interrupted=True)
                            job.update(status="pending", stage="중단됨 · 재개 대기", retry=True)
                    state.update(running=False, paused=True, message="중단된 작업을 대기열에 복구했습니다.")
        except BlockingIOError:
            return

    def reference(self, raw, *, picker=False):
        raw = cleaned(raw, 2048, required=True)
        if Path(raw).is_absolute() and self.external and picker:
            if os.name == "nt" and not re.fullmatch("[A-Za-z]:", Path(raw).drive):
                raise ValueError("로컬 참고 이미지를 선택하세요.")
            path = Path(raw).resolve(strict=True)
            if os.name == "nt" and not re.fullmatch("[A-Za-z]:", path.drive):
                raise ValueError("로컬 참고 이미지를 선택하세요.")
        else:
            path = self.file(raw)
        if not path.is_file() or path.suffix.lower() not in {".png", ".jpg", ".jpeg", ".webp"}:
            raise ValueError("PNG, JPEG 또는 WebP 이미지를 선택하세요.")
        if path.stat().st_size > 64*1024*1024:
            raise ValueError("참고 이미지가 너무 큽니다.")
        with Image.open(path, formats=["JPEG", "PNG", "WEBP"]) as source:
            if source.width * source.height > 32_000_000:
                raise ValueError("참고 이미지는 3200만 화소 이하로 준비하세요.")
            image = ImageOps.exif_transpose(source).convert("RGBA")
            image.info.clear()
            buffer = io.BytesIO()
            image.save(buffer, format="PNG")
        data = buffer.getvalue()
        key = hashlib.sha256(data).hexdigest()
        target = self.store(f"refs/{key}.png")
        if not target.exists() or digest(target) != key:
            atomic(target, data)
        return self.relative(target)

    def thumbnail(self, path):
        target = self.store(f"thumbs/{digest(path)}.png")
        if not target.exists():
            with Image.open(path) as source:
                source.thumbnail((256, 256))
                buffer = io.BytesIO()
                source.convert("RGBA").save(buffer, format="PNG")
            atomic(target, buffer.getvalue())
        return self.relative(target)

    def cache_source(self, path):
        key = digest(path)
        dest = self.store(f"models/{key}.glb")
        self._copy_verified(path, dest, key)
        return self.relative(dest), key

    @staticmethod
    def _copy_verified(path, dest, key):
        if not dest.exists():
            dest.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as stream:
                tmp = Path(stream.name)
            try:
                shutil.copyfile(path, tmp)
                if digest(tmp) != key:
                    raise ValueError("복사 중 모델이 변경되었습니다.")
                tmp.replace(dest)
            finally:
                tmp.unlink(missing_ok=True)
        elif digest(dest) != key:
            raise ValueError("라이브러리 모델이 손상되었습니다.")

    def cache_import(self, source, key, inputs):
        # glTF sidecars are part of this version. A later disk edit must not
        # change the model or the textures seen while viewing an older version.
        dependencies = inputs.get("dependencies", [])
        if source.suffix.lower() == ".glb" and not dependencies:
            model, checksum = self.cache_source(source)
            if checksum != inputs["source_sha256"]:
                raise ValueError("썸네일 생성 중 원본 모델이 변경되었습니다.")
            return model
        target = self.store(f"imports/{key}/{source.name}")
        total = 0
        for entry in dependencies:
            path = self.file(entry["path"])
            total += path.stat().st_size
            if total > 128*1024*1024 or not path.is_relative_to(source.parent):
                raise ValueError("외부 glTF 파일의 위치 또는 크기를 확인하세요.")
            relative = path.relative_to(source.parent).as_posix()
            dest = self.store(f"imports/{key}/{relative}")
            self._copy_verified(path, dest, entry["sha256"])
        self._copy_verified(source, target, inputs["source_sha256"])
        return self.relative(target)

    def restore_artifacts(self, job, *, interrupted=False):
        """Older checkpoints logged checks in order, without paths for rejected art."""
        if job["kind"] != "generate":
            return
        if not interrupted and "artifacts" in job and all(a.get("generated_at") for a in job["artifacts"]):
            return
        existing = {a["image"]: a for a in job.setdefault("artifacts", [])}
        for run in dict.fromkeys((job["id"], job.get("run_id", job["id"]))):
            try:
                path = self.store(f"jobs/{run}")
                if not path.is_dir():
                    continue
                files = []
                if not job.get("prompt") and re.fullmatch(
                        re.escape(ROOT) + "/refs/[0-9a-f]{64}[.]png", job.get("image", "")):
                    files.append((0, "concept", job["image"]))
                for file in path.glob("*.png"):
                    stem, _, number = file.stem.rpartition("-")
                    if (stem not in ("concept", "turnaround", *PARTS)
                            or not re.fullmatch("[0-9]{1,3}", number) or file.is_symlink()):
                        continue
                    stage = {"concept":"concept", "turnaround":"sheet"}.get(stem, "detail")
                    files.append((int(number), stage, self.relative(file)))
                checks = {"image": [], "sheet": []}
                latest = {}
                try:
                    checkpoint = read_json(self.store(f"jobs/{run}/attempt.json"))
                    for report in checkpoint.get("reports", []):
                        if isinstance(report, dict) and report.get("stage") in checks:
                            if "artifact_image" not in report:
                                checks[report["stage"]].append(report)
                            elif isinstance(report["artifact_image"], str):
                                latest[report["stage"], report["artifact_image"]] = report
                except (OSError, ValueError, TypeError, AttributeError):
                    pass  # An interrupted checkpoint may only have a PNG.
                for number, stage, image in sorted(files):
                    # Concept repair numbers still identify the correct report if a PNG was deleted.
                    if stage == "concept":
                        report = checks["image"][number] if number < len(checks["image"]) else None
                    else:
                        report = checks["sheet"].pop(0) if checks["sheet"] else None
                    source = self.file(image)
                    if source.is_relative_to(self.root) and source.suffix == ".png" and source.is_file():
                        # A retry can recheck the same PNG. Positional legacy records
                        # must never overwrite an already published review.
                        if existing.get(image, {}).get("score", -1) != -1:
                            report = None
                        key = ("image" if stage == "concept" else "sheet", image)
                        created = datetime.fromtimestamp(source.stat().st_mtime, timezone.utc)
                        record_artifact(job, image, stage, latest.get(key, report),
                                        generated_at=created.isoformat(timespec="milliseconds"))
            except (OSError, ValueError, TypeError, RuntimeError, OverflowError):
                continue  # Missing legacy output must not block a catalog refresh.

    def sync(self):
        """Join the real AssetDB by ID, keeping previously bound generated versions grouped."""
        from asset_thumbnail import import_info

        entries = self.file(".maha/assets/records")
        with self.edit() as state:
            for job in state["queue"]:
                self.restore_artifacts(job)
            known, pending = {}, {}
            for asset in state["assets"]:
                for item in asset["versions"]:
                    if item["asset_id"]:
                        known.setdefault(item["asset_id"], []).append((asset, item))
                    elif item.get("pending_import"):
                        pending.setdefault(item["sha256"], []).append((asset, item))
            warnings = []
            seen = set()
            for record in sorted(entries.glob("*.json")):
                try:
                    data = read_json(self.file(self.relative(record)))
                    asset_id = str(UUID(record.stem))
                    if (data["asset_id"] != asset_id or data["status"] != "ready"
                            or not re.fullmatch("[a-f0-9]{64}", data["key"])):
                        raise ValueError("에셋 레코드가 손상되었습니다.")
                    source = self.file(data["source"])
                    if not source.is_file() or source.suffix.lower() not in {".glb", ".gltf"}:
                        raise ValueError("모델 원본 파일이 없습니다.")
                    prior = known.get(asset_id, [])
                    generated = re.fullmatch(r"assets/generated/([0-9a-f]{64})(?:-restored-[0-9]+)?[.]glb",
                                             Path(data["source"]).as_posix())
                    interrupted = pending.get(generated[1], []) if generated else []
                    if prior and not interrupted and all(v.get("key") == data["key"] for _, v in prior):
                        source_sha = digest(source)
                        dependencies = prior[0][1].get("dependencies", [])
                        if (any(v["sha256"] != source_sha for _, v in prior)
                                or any(digest(self.file(item["path"])) != item["sha256"] for item in dependencies)):
                            raise ValueError("원본이 변경되었습니다. 에셋 패널에서 다시 가져오세요.")
                        seen.add(asset_id)
                        for _, v in prior:
                            v["stale"] = False
                        refresh = [v for _, v in prior if not v["thumbnail"] or
                                   not self.file(v["model"]).is_file() or
                                   (source.suffix.lower() == ".gltf" and not v["model"].startswith(ROOT + "/")) or
                                   v["thumbnail"] == f"{ROOT}/thumbs/{data['key']}.png" or
                                   not self.file(v["thumbnail"]).is_file()]
                        if not refresh:
                            continue
                        info = import_info(self, data, source)
                        for v in refresh:
                            for field in ("thumbnail", "model", "dependencies", "texture"):
                                v[field] = info[field]
                        continue
                    info = import_info(self, data, source)
                    seen.add(asset_id)
                    matched, changed = {}, {}
                    for asset, old in prior:
                        if (old["sha256"] == info["sha256"] and
                                old.get("dependencies", []) == info["dependencies"]):
                            old.update(key=data["key"], stale=False)
                            if not old.get("job"):
                                old.update(model=info["model"], thumbnail=info["thumbnail"], texture=info["texture"])
                            matched[asset["id"]] = old
                        else:
                            old.update(asset_id="", stale=True)
                            changed.setdefault(asset["id"], (asset, set()))[1].add(old["id"])
                    # If Studio stopped between writing an AssetDB record and
                    # saving its receipt, reattach it to the existing audit.
                    if interrupted and generated[1] == info["sha256"]:
                        for asset, version in interrupted:
                            version.update(asset_id=asset_id, key=data["key"], stale=False)
                            if version.pop("pending_import", None) == "manual":
                                asset.update(current=version["id"], updated=timestamp())
                            matched[asset["id"]] = version
                        pending.pop(generated[1])
                    category = info.pop("category", None)
                    if not prior and not matched:
                        asset = new_asset(category, source.stem[:120], "가져온 에셋")
                        state["assets"].append(asset)
                        changed[asset["id"]] = (asset, {""})
                    for uid, (asset, replaced) in changed.items():
                        current = matched.get(uid)
                        if not current:
                            current = version_record(asset, asset_id=asset_id, key=data["key"], **info)
                            asset["versions"].append(current)
                        if asset["current"] in replaced:
                            asset["current"] = current["id"]
                        asset["updated"] = timestamp()
                except (OSError, KeyError, ValueError, TypeError, IndexError) as exc:
                    warnings.append(f"{record.stem} · {exc}")
            for uid, versions in known.items():
                if uid not in seen:
                    for _, v in versions:
                        v["stale"] = True
            state["message"] = f"라이브러리 {len(state['assets'])}개 · 등록 에셋 {len(seen)}개"
            state["error"] = " / ".join(warnings)[:512]
