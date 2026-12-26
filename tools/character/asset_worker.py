"""Hidden Asset Studio worker. JSON requests are the same for Studio and the CLI."""
import argparse
from contextlib import nullcontext, redirect_stdout
from copy import deepcopy
import json
from pathlib import Path
import re
import sys
import tempfile
from uuid import uuid4

from asset_generation import Attempt, RejectedArt, issue
from asset_jobs import _job, activate, add_candidate, enqueue, flag, rank_group, validate_job
from asset_library import Library, edit_asset, lookup, read_json, save_json, select_version, timestamp
from asset_styles import cleaned, resolve_style, save_style
from categories import CATEGORIES


def preview_job(library, state, request):
    style = resolve_style(library, state, request.get("style") or {})
    category = request.get("category", "character")
    if category not in CATEGORIES:
        raise ValueError("알 수 없는 모델 카테고리입니다.")
    prompt = cleaned(request.get("prompt", ""), 4000, required=True)
    return _job(state, uuid4().hex, kind="style", style=style, category=category,
                prompt=prompt)


def command(library, state, request, assetcook):
    action = request["action"]
    receipt = {"jobs": []}
    if action == "enqueue":
        receipt["jobs"] = enqueue(library, state, request["items"])
        message = f"{len(receipt['jobs'])}개 작업을 대기열에 추가했습니다."
    elif action == "validate":
        receipt["jobs"] = [validate_job(state, request)["id"]]
        message = "모델 품질 검증을 요청했습니다."
    elif action == "preview_style":
        receipt["jobs"] = [preview_job(library, state, request)["id"]]
        message = "스타일 테스트를 요청했습니다."
    elif action in ("activate", "edit"):
        asset = lookup(state["assets"], request["asset"])
        if action == "activate":
            version = select_version(asset, request["version"])
            activate(library, asset, version, assetcook, state=state)
            receipt["asset_id"] = version["asset_id"]
            message = f"이후 장면 배치에 v{version['number']}을 사용합니다."
        else:
            edit_asset(asset, request)
            for job in state["queue"]:
                if job["asset"] == asset["id"]:
                    job["name"] = asset["name"]
            message = "라이브러리에 변경 내용을 저장했습니다."
    elif action == "save_style":
        flag(request, "duplicate")
        flag(request, "activate", True)
        style = save_style(library, state, request)
        receipt["style_id"] = style["id"]
        message = f"스타일 {style['name']} v{style['version']} 저장 완료"
    elif action == "select_style":
        style = lookup(state["styles"], request["style_id"])
        state["active_style"] = style["id"]
        message = f"기본 스타일 · {style['name']}"
    elif action == "run":
        receipt["jobs"] = [j["id"] for j in state["queue"] if j["status"] == "pending"]
        if not receipt["jobs"]:
            raise ValueError("대기 중인 작업이 없습니다.")
        message = "대기열 실행을 시작합니다."
    elif action == "pause":
        if not state["running"]:
            raise ValueError("실행 중인 작업이 없습니다.")
        state["paused"] = True
        message = "현재 작업이 끝나면 대기열을 일시 정지합니다."
    elif action in ("remove", "retry"):
        job = lookup(state["queue"], request["job"])
        if action == "remove":
            if job["status"] not in ("pending", "failed"):
                raise ValueError("대기 또는 실패한 작업만 제거할 수 있습니다.")
            state["queue"].remove(job)
            rank_group(library, state, job["group"], assetcook)
            if job["asset"] and not any(j["asset"] == job["asset"] for j in state["queue"]):
                asset = lookup(state["assets"], job["asset"])
                if not asset["versions"]:
                    state["assets"].remove(asset)
            message = "대기열에서 제거했습니다."
        else:
            if job["status"] != "failed":
                raise ValueError("실패한 작업만 재시도할 수 있습니다.")
            # Only an explicit quality retry gets a fresh seed. Transient failures
            # reuse the last successful checkpoints, and cook failures only reimport.
            library.restore_artifacts(job)
            if job.get("regenerate") and not job.get("publish_retry"):
                job.update(seed=int(uuid4().hex[:13], 16), run_id=uuid4().hex)
                job.pop("version", None)
                job.pop("regenerate", None)
            job.update(status="pending", stage="재시도 대기", error="", retry=True)
            receipt["jobs"] = [job["id"]]
            message = "재시도할 작업을 대기열에 추가했습니다."
    else:
        raise ValueError("지원하지 않는 에셋 작업입니다.")
    state.update(message=message, error="")
    return receipt


def execute_one(library, job_id, assetcook):
    with library.edit() as state:
        if state["paused"]:
            return False
        job = next((j for j in state["queue"] if j["id"] == job_id), None)
        if not job or job["status"] != "pending":
            return True
        job.update(status="running", started=timestamp(), stage="준비 중", error="")
        library.restore_artifacts(job)
        attempt_job = deepcopy(job)

    def notify(stage):
        with library.edit() as state:
            current = lookup(state["queue"], job_id)
            current["stage"] = stage
            if "artifacts" in attempt_job:
                current["artifacts"] = attempt_job["artifacts"]

    try:
        # Retry just the import after a cooking failure.
        result = None if attempt_job.get("publish_retry") else Attempt(library, attempt_job, notify).run()
        with library.edit() as state:
            job = lookup(state["queue"], job_id)
            job.update(status="done", stage="완료", finished=timestamp())
            if job["kind"] == "style":
                state["style_preview"] = job["preview"] = result
                state["message"] = "스타일 테스트 이미지를 생성했습니다."
            else:
                if result is not None:
                    candidate = add_candidate(library, state, job, result)
                    job["version"] = candidate["id"]
                    if not candidate["eligible"]:
                        review = any(i.get("action") == "review" for i in candidate["quality"]["issues"])
                        job.update(status="failed", stage="품질 검토 필요",
                                   regenerate=job["kind"] == "generate" and not review,
                                   error=issue(candidate["quality"])["problem"])
                job.pop("publish_retry", None)
                rank_group(library, state, job["group"], assetcook)
    except Exception as error:
        # One failed request must not discard successful attempts in the same batch.
        with library.edit() as state:
            job = lookup(state["queue"], job_id)
            job.update(status="failed", stage="실패", finished=timestamp(),
                       regenerate=isinstance(error, RejectedArt),
                       error=str(error)[:500] or type(error).__name__)
            rank_group(library, state, job["group"], assetcook)
    return True


def run_jobs(library, ids, assetcook):
    try:
        for job_id in ids:
            if not execute_one(library, job_id, assetcook):
                break
    finally:
        with library.edit() as state:
            state["running"] = False
            selected = set(ids)
            jobs = [j for j in state["queue"] if j["id"] in selected]
            for job in jobs:
                if job["status"] == "running":
                    job.update(status="pending", stage="중단됨 · 재개 대기")
                    state["paused"] = True
            groups = {j["group"] for j in jobs}
            failed = [j for j in state["queue"] if j["status"] == "failed" and
                      (j["id"] in selected or (j["group"] in groups and j.get("publish_retry")))]
            done = sum(j["status"] == "done" for j in jobs)
            prefix = "일시 정지" if state["paused"] else "작업 종료"
            state["message"] = f"{prefix} · 완료 {done} · 실패 {len(failed)}"
            state["error"] = failed[-1]["error"] if failed else ""
    return {"completed": done, "failed": len(failed)}


def handle(library, request, assetcook, acknowledge=None):
    if not isinstance(request, dict):
        raise ValueError("JSON 명령이 필요합니다.")
    action = request["action"]
    if action == "state":
        return library.read()
    library.recover()
    if action == "sync":
        if library.read()["running"]:
            # Reopening Studio while a worker owns this project is a read-only attach.
            return {"revision": library.read()["revision"]}
        with library.worker():
            library.sync()
        return {"revision": library.read()["revision"]}
    start = (action in ("run", "validate", "preview_style") or
             action in ("enqueue", "retry") and flag(request, "start"))
    with library.worker() if start or action == "activate" else nullcontext():
        with library.edit() as state:
            if "revision" in request and request["revision"] != state["revision"]:
                raise ValueError("목록이 변경되었습니다. 새로고침 후 다시 시도하세요.")
            receipt = command(library, state, request, assetcook)
            if start:
                state.update(running=True, paused=False)
            receipt["revision"] = state["revision"] + 1
        if start:
            if acknowledge:
                acknowledge(receipt)
            receipt.update(run_jobs(library, receipt["jobs"], assetcook))
        return receipt


def studio_channel(request, response):
    if not request or not response or request.name != "request.json" or response.name != "reply.json":
        raise ValueError("Invalid Studio IPC names")
    folder = request.parent
    if (response.parent != folder or folder.resolve(strict=True).parent != Path(tempfile.gettempdir()).resolve()
            or not re.fullmatch(r"MachAssets-[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}", folder.name)
            or folder.is_symlink() or getattr(folder, "is_junction", lambda: False)()
            or request.is_symlink() or response.is_symlink()):
        raise ValueError("Invalid Studio IPC directory")
    return folder


def release_channel(folder):
    if not (folder / "detached").is_file():
        return
    try:
        for name in ("reply.json", "detached"):
            (folder / name).unlink(missing_ok=True)
        folder.rmdir()
    except OSError:
        # The editor can observe the final receipt and release the same channel.
        pass


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--assetcook", type=Path, required=True)
    parser.add_argument("--external-images", action="store_true",
                        help="Permit absolute paths from a trusted native file picker")
    parser.add_argument("--request", type=Path, help="JSON request, defaults to stdin")
    parser.add_argument("--response", type=Path, help="Write an early acknowledgement for Studio")
    parser.add_argument("--studio-ipc", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    channel = studio_channel(args.request, args.response) if args.studio_ipc else None
    acknowledged = False

    def acknowledge(receipt):
        nonlocal acknowledged
        if args.response:
            save_json(args.response, dict(ok=True, final=False, result=receipt))
            acknowledged = True
    try:
        try:
            request = read_json(args.request) if args.request else json.load(sys.stdin)
        finally:
            if channel:
                args.request.unlink(missing_ok=True)
        library = Library(args.project, external=args.external_images)
        with redirect_stdout(sys.stderr):
            result = handle(library, request, args.assetcook.resolve(), acknowledge)
        reply = dict(ok=True, result=result)
    except Exception as error:
        reply = dict(ok=False, error=str(error)[:650] or type(error).__name__)
    if args.response:
        if not acknowledged or args.response.parent.is_dir():
            save_json(args.response, dict(reply, final=True))
        if channel:
            release_channel(channel)
    else:
        print(json.dumps(reply, ensure_ascii=False, allow_nan=False))
    return 0 if reply["ok"] and not reply["result"].get("failed") else 1


if __name__ == "__main__":
    sys.exit(main())
