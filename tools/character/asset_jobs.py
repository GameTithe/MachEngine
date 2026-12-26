"""Project queue, candidate ranking and immutable AssetDB publication."""
from copy import deepcopy
from pathlib import Path
from uuid import uuid4

from asset_library import (digest, lookup, new_asset, read_json, select_version, timestamp,
                           version_record)
from asset_styles import cleaned
from categories import CATEGORIES
from pipeline import publish_model


def flag(command, name, default=False):
    value = command.get(name, default)
    if type(value) is not bool:
        raise ValueError(name + " 값은 true 또는 false여야 합니다.")
    return value


def _job(state, group, *, asset=None, style=None, **data):
    item = dict(id=uuid4().hex, asset=asset["id"] if asset else "", group=group,
                name=asset["name"] if asset else "스타일 테스트",
                category=asset["category"] if asset else "character",
                style=deepcopy(style or lookup(state["styles"], state["active_style"])),
                prompt="", image="", attempt=1, count=1, seed=0, status="pending", stage="대기",
                error="", visual=True, repair=True, artifacts=[], created=timestamp(), kind="generate")
    item.update(data)
    state["queue"].append(item)
    return item


def enqueue(library, state, requests):
    if not isinstance(requests, list) or not 1 <= len(requests) <= 100:
        raise ValueError("한 번에 1~100개 항목을 입력하세요.")
    ids = []
    for entry in requests:
        if not isinstance(entry, dict):
            raise ValueError("잘못된 생성 항목입니다.")
        count = entry.get("count", 1)
        if type(count) is not int or not 1 <= count <= 99:
            raise ValueError("시도 횟수는 1~99 사이의 정수여야 합니다.")
        source = lookup(state["assets"], entry["asset"]) if entry.get("asset") else None
        category = entry.get("category") or (source["category"] if source else "character")
        if category not in CATEGORIES:
            raise ValueError("알 수 없는 모델 카테고리입니다.")
        if source and category != source["category"]:
            raise ValueError("다른 카테고리는 새 에셋으로 생성하세요.")
        version = None
        if entry.get("version"):
            if not source:
                raise ValueError("기준 에셋 ID가 필요합니다.")
            version = select_version(source, entry["version"])
        prompt = cleaned(entry.get("prompt", ""), 4000)
        image = entry.get("image", "")
        if version:
            if "prompt" not in entry:
                prompt = version["prompt"]
            if "image" not in entry:
                image = version["concept"] or version["image"] or version["preview"] or version["thumbnail"]
        if not image and not prompt:
            raise ValueError("프롬프트 또는 참고 이미지를 선택하세요.")
        if image:
            image = library.reference(image, picker=bool(entry.get("image")))
        style = lookup(state["styles"], entry.get("style_id") or state["active_style"])
        if version and not entry.get("style_id") and version.get("style"):
            style = version["style"]
        if not source or flag(entry, "variation"):
            name = cleaned(entry.get("name", ""), 120) or (" ".join(prompt.split())[:45] if prompt else "")
            if not name:
                name = Path(entry.get("image") or "").stem[:60] or CATEGORIES[category].label
            asset = new_asset(category, name)
            state["assets"].append(asset)
        else:
            asset = source
        group = uuid4().hex
        for attempt in range(1, count+1):
            job = _job(state, group, asset=asset, style=style, prompt=prompt, image=image,
                       attempt=attempt, count=count, visual=flag(entry, "visual", True),
                       repair=flag(entry, "repair", True), parent=version["id"] if version else "",
                       seed=int(uuid4().hex[:13], 16))
            ids.append(job["id"])
    return ids


def validate_job(state, request):
    asset = lookup(state["assets"], request["asset"])
    version = select_version(asset, request.get("version"))
    if Path(version["model"]).suffix.lower() != ".glb":
        raise ValueError("품질 검증은 내장 텍스처 GLB에서 지원합니다.")
    return _job(state, uuid4().hex, asset=asset, kind="validate", parent=version["id"],
                style=version["style"] or lookup(state["styles"], "custom"),
                prompt=version["prompt"], image=version["image"], seed=version["seed"],
                visual=flag(request, "visual", True), repair=flag(request, "repair", True))


def activate(library, asset, version, assetcook, *, state=None, owner=None):
    if version["critical"] or (version.get("stale") and version["asset_id"]) or not (version["eligible"] or version["asset_id"]):
        raise ValueError("검증을 통과한 후보만 등록할 수 있습니다.")
    model = library.file(version["model"])
    if digest(model) != version["sha256"]:
        raise ValueError("검증 이후 모델이 변경되었습니다. 다시 검증하세요.")
    if not version["asset_id"]:
        if read_json(library.file("project.maha.json"))["project_id"] != library.project_id:
            raise ValueError("작업 대상 프로젝트가 변경되었습니다.")
        if state is not None:
            # Keep the audited GLB and its owner durable before assetcook makes
            # an external record visible. Resume publication only, never inference.
            version["pending_import"] = "batch" if owner else "manual"
            if owner:
                owner.update(status="pending", stage="등록 재개 대기", publish_retry=True)
            library.savepoint(state)
        result = publish_model(model, library.project, assetcook, receipt=True)
        if result.get("status") != "ready":
            raise ValueError("AssetDB 등록 상태를 확인할 수 없습니다.")
        version.update(asset_id=result["asset_id"], key=result["key"], stale=False)
    version.pop("pending_import", None)
    asset.update(current=version["id"], updated=timestamp())


def rank_group(library, state, group, assetcook):
    jobs = [j for j in state["queue"] if j["group"] == group]
    if (not jobs or jobs[0]["kind"] != "generate" or not jobs[0]["asset"]
            or any(j["status"] in ("pending", "running") for j in jobs)):
        return
    asset = lookup(state["assets"], jobs[0]["asset"])
    candidates = [v for v in asset["versions"] if v["group"] == group]
    for v in candidates:
        v["best"] = False
    attempts = {j["version"]: j for j in jobs if j.get("version")}
    passed = [v for v in candidates if v["id"] in attempts and v["eligible"] and not v["critical"]]
    if not passed:
        return
    winner = max(passed, key=lambda v: (v["score"], -len(v["repairs"]), -v["attempt"]))
    winner["best"] = True
    if asset["current"]:
        current = select_version(asset)
        if (current["score"] > winner["score"] and current["eligible"] and not current.get("stale")):
            return
    owner = attempts[winner["id"]]
    if owner["status"] == "failed" and owner.get("publish_retry"):
        return
    try:
        activate(library, asset, winner, assetcook, state=state, owner=owner)
    except Exception as error:
        owner.update(status="failed", stage="등록 실패", error=str(error)[:500], publish_retry=True)
        return
    owner.update(status="done", stage="완료", error="")
    owner.pop("publish_retry", None)


def add_candidate(library, state, job, candidate):
    asset = lookup(state["assets"], job["asset"])
    version = version_record(asset, group=job["group"], attempt=job["attempt"],
                             count=job["count"], style=deepcopy(job["style"]),
                             image=job["image"], prompt=job["prompt"], parent=job.get("parent", ""),
                             job=job["id"], **candidate)
    version["metadata"] = library.write_record(f"versions/{version['id']}.json", version)
    asset["versions"].append(version)
    asset["updated"] = timestamp()
    return version
