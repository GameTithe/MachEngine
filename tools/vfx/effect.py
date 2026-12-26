"""MachEngine's self-contained AetherFX profile and immutable local reviews."""
from concurrent.futures import ThreadPoolExecutor, wait
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
from uuid import uuid4

from PIL import Image, ImageStat

from registry import MAX_EFFECT, check_path, encoded, number, parse, read, sha

ROOT = Path(os.environ.get("MAHA_AETHERFX_ROOT", Path.home() / "MachAI" / "AetherFX"))
BINARY = ROOT / "build/bin/aetherfx.exe"
EXAMPLES = ROOT / "examples/effects"
RESOURCE_KEYS = {"texture": {"width", "height", "frames"}, "mesh": {"segments", "variants"},
                 "particle_system": {"max_particles"}}
REVISION = re.compile(r"\d{8}-\d{6}-[0-9a-f]{8}")
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)


def examples():
    # meteor의 max_particles 컨트롤은 런타임의 고정 메모리 한도를 변경한다.
    return sorted(p.stem for p in EXAMPLES.glob("*.json") if p.stem != "meteor")


def example(name):
    if name not in examples():
        raise ValueError("설치된 AetherFX 예제를 선택하세요.")
    return read(EXAMPLES / (name + ".json"))


def integer(params, key, default, limit):
    value = params.get(key, default)
    if type(value) is not int or not 1 <= value <= limit:
        raise ValueError(f"{key} 값은 1부터 {limit} 사이의 정수여야 합니다.")
    return value


def profile(doc, *, editing=False):
    """Bound allocations and reject external resource reads before handing a graph to C++."""
    if not isinstance(doc, dict) or doc.get("schema_version") != "0.1.0":
        raise ValueError("AetherFX 0.1.0 JSON만 사용할 수 있습니다.")
    if not number(doc.get("duration"), 0, 120) or not doc["duration"]:
        raise ValueError("이펙트 길이는 0초 초과, 120초 이하여야 합니다.")
    if not isinstance(doc.get("name"), str) or not number(doc.get("time_scale", 1), 0.1, 8):
        raise ValueError("이펙트 이름과 기본 재생 속도를 확인하세요.")
    for key in ("layers", "controls"):
        items = doc.get(key, [])
        if not isinstance(items, list) or any(not isinstance(x, dict) or not isinstance(x.get("id"), str)
                                              for x in items):
            raise ValueError(f"{key} 목록을 확인하세요.")
    nodes = doc.get("nodes")
    if not isinstance(nodes, list) or not (0 if editing else 1) <= len(nodes) <= 256:
        raise ValueError("마하 이펙트는 1~256개 노드를 지원합니다.")
    kinds = {}
    pixels = particles = 0
    for node in nodes:
        if not isinstance(node, dict) or not isinstance(node.get("id"), str):
            raise ValueError("노드 식별자를 확인하세요.")
        kind, params = node.get("type"), node.get("parameters", {})
        if not isinstance(kind, str) or not isinstance(params, dict) or node["id"] in kinds:
            raise ValueError("노드 유형과 매개변수를 확인하세요.")
        kinds[node["id"]] = kind
        if "path" in params:
            raise ValueError("외부 경로를 사용하지 않는 절차형 텍스처와 기본 메시만 지원합니다.")
        if kind == "texture":
            width = integer(params, "width", 256, 2048)
            height = integer(params, "height", 256, 2048)
            frames = integer(params, "frames", 1, 64)
            if params.get("source", "procedural") != "procedural" or width * frames > 8192:
                raise ValueError("절차형 텍스처의 가로 크기 × 프레임 수는 8192 이하여야 합니다.")
            pixels += width * height * frames
        if kind == "mesh":
            if params.get("source", "primitive") != "primitive":
                raise ValueError("기본 형태의 메시만 사용할 수 있습니다.")
            integer(params, "segments", 24, 64)
            integer(params, "variants", 1, 8)
        if kind == "particle_system":
            particles += integer(params, "max_particles", 10000, 65536)
    if pixels > 4194304 or particles > 65536:
        raise ValueError("텍스처 4,194,304픽셀 또는 파티클 65,536개 한도를 초과했습니다.")
    for control in doc.get("controls", []):
        if not isinstance(control.get("bindings", []), list):
            raise ValueError("컨트롤 연결 목록을 확인하세요.")
        for binding in control.get("bindings", []):
            if (not isinstance(binding, dict) or not isinstance(binding.get("node"), str)
                    or not isinstance(binding.get("parameter"), str)):
                raise ValueError("컨트롤의 노드와 매개변수를 확인하세요.")
            if binding.get("parameter") in RESOURCE_KEYS.get(kinds.get(binding.get("node")), ()):
                raise ValueError("컨트롤로 리소스 할당량을 변경할 수 없습니다.")


def locked_data(doc, locked):
    """Also pin shared nodes, controls and timing used by the selected layers."""
    if not locked:
        return None
    nodes = doc["nodes"]
    layers = set(locked)
    if not layers <= {x["id"] for x in doc.get("layers", [])}:
        raise ValueError("잠근 레이어를 찾을 수 없습니다.")
    pins = {"$effect"} | {n["id"] for n in nodes if n.get("layer") in layers}
    changed = True
    while changed:
        before = len(pins)
        for node in nodes:
            refs = {node["parent"]} if node.get("parent") else set()
            for values in node.get("inputs", {}).values():
                for value in values if isinstance(values, list) else [values]:
                    refs.add(value.split(".")[0])
            if node["id"] in pins:
                pins.update(refs)
                if node.get("layer"):
                    layers.add(node["layer"])
            elif node["type"] in ("emitter", "event") and refs & pins:
                pins.add(node["id"])
        changed = len(pins) != before
    return ([n for n in nodes if n["id"] in pins],
            [x for x in doc["layers"] if x["id"] in layers],
            [c for c in doc.get("controls", []) if any(b["node"] in pins for b in c.get("bindings", []))],
            doc["seed"], doc["duration"], doc.get("time_scale", 1), doc.get("timeline"))


def edit(data, *, controls=None, layers=None, seed=None, speed=None):
    doc = parse(data)
    profile(doc)
    if seed is not None:
        if type(seed) is not int or not 0 <= seed <= 4294967295:
            raise ValueError("시드는 0~4294967295 범위의 정수입니다.")
        doc["seed"] = seed
    if speed is not None:
        if not number(speed, 0.1, 8):
            raise ValueError("기본 재생 속도는 0.1~8배 사이입니다.")
        doc["time_scale"] = speed
    for key, changes in [("controls", controls), ("layers", layers)]:
        lookup = {item["id"]: item for item in doc.get(key, [])}
        for name, value in (changes or {}).items():
            if name not in lookup:
                raise ValueError(f"항목을 찾지 못했습니다. {name}")
            item = lookup[name]
            if key == "controls":
                if not number(value, item.get("min", 0), item.get("max", 3)):
                    raise ValueError(f"{name} 값의 허용 범위를 확인하세요.")
                item["value"] = value
            elif type(value) is bool:
                item["enabled"] = value
            else:
                raise ValueError("레이어 설정은 불리언만 가능합니다.")
    return encoded(doc)


def run_tools(folder, *calls):
    """One isolated CLI process per batch. Even a failed native render has a deadline."""
    if not BINARY.is_file():
        raise RuntimeError("AetherFX CLI가 없습니다. tools/vfx의 설치 스크립트를 실행하세요.")
    requests = [("load_effect", {"path": "effect.json"}), *calls]
    lines = [json.dumps(dict(jsonrpc="2.0", id=i, method=m, params=p)) for i, (m, p) in enumerate(requests)]
    result = subprocess.run([BINARY, "serve", "--output-dir", "."], cwd=folder, capture_output=True,
                            input=("\n".join(lines) + "\n").encode(), creationflags=NO_WINDOW, timeout=180)
    replies = [json.loads(line) for line in result.stdout.splitlines()]
    if result.returncode or len(replies) != len(requests):
        raise RuntimeError(f"AetherFX가 종료되었습니다. 코드 {result.returncode}")
    output = []
    for i, reply in enumerate(replies):
        if reply.get("error"):
            raise ValueError(reply["error"]["message"][:400])
        if reply.get("id") != i:
            raise RuntimeError("AetherFX 응답 순서가 잘못되었습니다.")
        result = reply["result"]
        diag = result.get("diagnostics", {})
        if not diag.get("ok", True):
            error = next(item for item in diag["items"] if item["severity"] == "error")
            raise ValueError(f"{error['code']} · {error['message']}")
        output.append(result)
    return output


def luminance(path):
    with Image.open(path, formats=["PNG"]) as image:
        return ImageStat.Stat(image.convert("L")).mean[0]


def complete_png(path):
    # 병렬 렌더가 파일을 연 시점에는 아직 이미지가 완성되지 않았을 수 있다.
    try:
        with path.open("rb") as image:
            image.seek(-12, os.SEEK_END)
            return image.read() == b"\0\0\0\0IEND\xaeB`\x82"
    except OSError:
        return False


def render_batch(folder, *calls, pattern, stage, offset, total, progress):
    if progress is None:
        return run_tools(folder, *calls)
    progress(stage, offset, total)
    completed = set()
    # CLI의 배치 응답과 시간 제한은 그대로 두고, 완료된 프레임만 집계한다.
    with ThreadPoolExecutor(max_workers=1) as worker:
        future = worker.submit(run_tools, folder, *calls)
        while wait([future], timeout=0.1).not_done:
            before = len(completed)
            for path in folder.glob(pattern):
                if path not in completed and complete_png(path):
                    completed.add(path)
            if len(completed) != before:
                progress(stage, offset + len(completed), total)
        return future.result()


def render(folder, original=None, locked=(), *, progress=None):
    if progress is not None:
        progress("이펙트 검증 중")
    loaded, timeline = run_tools(folder, ("get_timeline", {}))
    if locked:
        baseline, = run_tools(original)
        if locked_data(loaded["effect"], locked) != locked_data(baseline["effect"], locked):
            raise ValueError("잠긴 레이어, 공용 노드 또는 시간 설정이 바뀌었습니다. 원본은 유지됩니다.")
    fps = min(60, 72 / timeline["wall_duration"])
    # AetherFX render_sequence와 같은 방식으로 첫 프레임을 포함한다.
    count = int(timeline["wall_duration"] * fps + 1e-9) + 1
    angles = 6
    total = count + angles + 1
    settings = {"ground_plane": False, "grid": False, "background": [0.018, 0.023, 0.033, 1]}
    _, preview = render_batch(folder, ("render_preview", {
        "fps": fps, "width": 480, "height": 300, "settings": settings, "out_dir": "preview"}),
        pattern="preview/frame_*.png", stage="시간별 미리보기 렌더 중", offset=0,
        total=total, progress=progress)
    count = preview["statistics"]["frame_count"]
    total = count + angles + 1
    if progress is not None:
        progress("대표 프레임 선택 중", count, total)
    peak = max(range(count), key=lambda i: luminance(folder / "preview" / f"frame_{i:04d}.png"))
    time = peak / fps * timeline["time_scale"]
    _, orbit, hero = render_batch(folder,
        ("render_turntable", {"time": time, "width": 384, "height_px": 256,
                              "frames": angles, "settings": settings}),
        ("render_frame", {"time": time, "width": 720, "height": 450,
                          "path": "peak.png", "settings": settings}),
        pattern="*_turntable/frame_*.png", stage="6방향과 대표 프레임 렌더 중", offset=count,
        total=total, progress=progress)
    (folder / orbit["out_dir"]).rename(folder / "angles")
    if progress is not None:
        progress("미리보기 렌더 완료", total, total)
    return {"fps": fps, "count": count, "peak": peak, "wall_duration": timeline["wall_duration"],
            "diagnostics": loaded["diagnostics"], "render": preview["statistics"]["render"],
            "coverage": hero["image_stats"]["coverage"]}


def revision(work, key):
    if not REVISION.fullmatch(key):
        raise ValueError("작업 기록에서 시안을 선택하세요.")
    folder = work / key
    info = parse(read(folder / "review.json"))
    data = read(folder / "effect.json")
    if (not isinstance(info, dict) or info.get("revision") != key or sha(data) != info.get("sha256") or
            type(info.get("count")) is not int or not 1 <= info["count"] <= 73 or
            not number(info.get("fps"), 0.01, 60)):
        raise ValueError("시안 원본이 변경되었습니다. 파일에서 다시 불러오세요.")
    profile(parse(data))
    return info, data


def draft(work, data, *, parent=None, locked=(), notes="", reference=None, progress=None):
    if len(data) > MAX_EFFECT:
        raise ValueError("이펙트 원본은 최대 4 MiB입니다.")
    doc = parse(data)
    profile(doc)
    if locked and not parent:
        raise ValueError("레이어를 잠그려면 원본 시안을 선택하세요.")
    if parent:
        revision(work, parent)
    check_path(work)
    work.mkdir(parents=True, exist_ok=True)
    key = datetime.now(timezone.utc).strftime("%Y%m%d-%H%M%S-") + uuid4().hex[:8]
    with tempfile.TemporaryDirectory(dir=work) as temp:
        folder = Path(temp)
        (folder / "effect.json").write_bytes(data)
        review = render(folder, work / parent if parent else None, locked, progress=progress)
        review.update(revision=key, sha256=sha(data), name=doc["name"], parent=parent,
                      locked=list(locked), notes=notes)
        if reference:
            (folder / "reference.png").write_bytes(reference)
        (folder / "review.json").write_bytes(encoded(review))
        folder.rename(work / key)
    return review
