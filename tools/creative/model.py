"""Generate an editable Blender prop or a reviewed image-to-mesh asset in a fresh job folder."""
from contextlib import redirect_stdout
import io
import json
import math
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

if __package__:
    from . import model_character
else:
    import model_character


SHAPES = {
    "sword": "weapon", "axe": "weapon", "spear": "weapon", "staff": "weapon", "shield": "weapon",
    "chest": "prop", "potion": "prop", "crystal": "prop", "pillar": "environment",
}
SIZES = {"weapon": 1.0, "prop": 0.5, "environment": 4.0, "vehicle": 4.5, "creature": 1.5, "character": 1.8}
PALETTE = {"primary": "#17D9C4", "secondary": "#EEB852", "accent": "#1D3052"}
CHARACTER = Path(__file__).resolve().parents[1] / "character"
WAITING = "다른 모델링 작업이 끝나기를 기다리는 중"
PART_KINDS = ("box", "cylinder", "sphere", "cone", "torus", "crystal")
PART_MATERIALS = ("primary", "secondary", "accent", "steel", "dark")
VECTOR_RANGES = {"center": (-4, 4), "size": (.01, 4), "rotation": (-360, 360)}


class _SlotMessages(io.StringIO):
    """Forward the shared modeling mutex's wait notice without leaking raw tool output."""

    def __init__(self, progress):
        super().__init__()
        self.output, self.progress = sys.stdout, progress

    def write(self, message):
        if message.startswith(WAITING):
            with redirect_stdout(self.output):
                self.progress(WAITING)
        return len(message)


def _part(item):
    if not isinstance(item, dict) or set(item) != {"kind", "material", "mirror", *VECTOR_RANGES}:
        raise ValueError("조립 부품의 형태, 재질, 대칭, 중심, 크기, 회전을 모두 지정하세요.")
    if (item["kind"] not in PART_KINDS or item["material"] not in PART_MATERIALS
            or type(item["mirror"]) is not bool):
        raise ValueError("조립 부품의 형태와 재질, 대칭 여부를 확인하세요.")
    result = dict(item)
    for key, (low, high) in VECTOR_RANGES.items():
        vector = item[key]
        if (not isinstance(vector, list) or len(vector) != 3 or
                any(type(x) not in (int, float) or not low <= x <= high for x in vector)):
            raise ValueError(f"조립 부품의 {key}는 축마다 {low}~{high} 사이의 수로 지정하세요.")
        result[key] = list(vector)
    if item["mirror"] and abs(item["center"][0]) < .005:
        raise ValueError("좌우 복제할 부품의 중심 X 절댓값은 0.005 이상이어야 합니다.")
    return result


def validate(spec):
    """No file paths, Python snippets, node graphs or external commands from the planner."""
    keys = {"method", "category", "shape", "parts", "size", "prompt", "detail", "seed", *PALETTE}
    if not isinstance(spec, dict) or not spec.keys() <= keys:
        raise ValueError("지원하는 모델 항목만 지정하세요.")
    method, category = spec.get("method"), spec.get("category")
    if method not in ("blender", "pixal", "kit") or not isinstance(category, str) or category not in SIZES:
        raise ValueError("모델 생성 방식 또는 카테고리를 확인하세요.")
    shape = spec.get("shape")
    if method == "blender" and (not isinstance(shape, str) or SHAPES.get(shape) != category):
        raise ValueError("Blender 모델의 형태와 카테고리가 일치해야 합니다.")
    if method == "pixal" and shape is not None:
        raise ValueError("Pixal3D는 원화 설명으로 형태를 결정합니다.")
    prompt = spec.get("prompt")
    if (not isinstance(prompt, str) or len(prompt) > 1600 or not prompt.strip()
            or any(ord(c) < 32 and c not in "\n\r\t" for c in prompt)):
        raise ValueError("모델 설명을 1~1600자로 지정하세요.")
    options = {"seed": 42, "detail": "ornate", "size": SIZES[category], **spec, "prompt": prompt.strip()}
    parts = options.pop("parts", None)
    if method == "kit":
        if shape is not None or category not in ("weapon", "prop", "vehicle", "environment"):
            raise ValueError("조립 모델은 지정 형상 없이 무기, 소품, 탈것, 환경에 사용할 수 있습니다.")
        if not isinstance(parts, list) or not 1 <= len(parts) <= 32:
            raise ValueError("조립 모델의 부품은 1~32개로 지정하세요.")
        options["parts"] = [_part(item) for item in parts]
    elif parts not in (None, []):
        raise ValueError("부품 목록은 조립 모델에만 사용됩니다.")
    if options["detail"] not in ("simple", "ornate"):
        raise ValueError("장식은 simple 또는 ornate 중 선택하세요.")
    if type(options["seed"]) is not int or not 0 <= options["seed"] <= 2**31-1:
        raise ValueError("모델 시드는 0~2147483647 정수여야 합니다.")
    size = options["size"]
    if type(size) not in (float, int) or not 0.1 <= size <= 8 or not math.isfinite(size):
        raise ValueError("모델 크기는 0.1~8 m 사이로 지정하세요.")
    if category == "character" and size != 1.8:
        raise ValueError("인간형 리그의 높이는 1.8 m로 고정됩니다.")
    for key, default in PALETTE.items():
        color = options.get(key, default)
        if not isinstance(color, str) or not re.fullmatch(r"#[a-fA-F0-9]{6}", color):
            raise ValueError("색상은 #RRGGBB 형식으로 지정하세요.")
        if method != "pixal" or key in options:
            options[key] = color.upper()
    return options


def _save(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False), encoding="utf-8")


def _turnaround(prompt):
    # Wide front and back silhouettes must fit the same cell width as narrow side profiles.
    return (prompt.replace("Landscape 2:1.", "Landscape 3:1.") +
            " Use four invisible EQUAL WIDTH cells, without borders. Leave a full-height transparent gutter "
            "centred at x=25%, 50% and 75%. Keep even the fingertips within the middle 80% of each cell. "
            "Use the same figure height in all views. Side profiles should have more empty space.")


def _art(spec, output, progress):
    from categories import art_prompt
    from codex_art import generate as draw
    from quality import inspect_image

    palette = ", ".join(f"{key} {spec[key]}" for key in PALETTE if key in spec)
    brief = f"{spec['prompt']}\nDesign detail: {spec['detail']}."
    if palette:
        brief += f" Palette: {palette}."
    reference = None
    for stage, label in (("concept", "원화"), ("turnaround", "4면도")):
        progress(f"ChatGPT · {label} 생성 및 구도 확인")
        target = output / (stage + ".png")
        prompt = art_prompt(spec["category"], stage, brief)
        if stage == "turnaround" and spec["category"] == "character":
            prompt = _turnaround(prompt)
        with redirect_stdout(io.StringIO()):
            target.write_bytes(draw(prompt, reference))
        report = inspect_image(target, spec["category"], turnaround=stage == "turnaround")
        if (stage == "turnaround" and not report["eligible"] and
                any(issue["code"] == "joined_views" for issue in report["issues"])):
            progress("ChatGPT · 첫 원화를 유지하고 4면도 여백을 한 번 보정")
            target.rename(output / "turnaround-rejected.png")
            _save(output / "turnaround-rejected.json", report)
            prompt = _turnaround(art_prompt(spec["category"], stage,
                "Preserve the reference exactly. Shrink all four silhouettes to leave more transparent space."))
            with redirect_stdout(io.StringIO()):
                target.write_bytes(draw(prompt, reference))
            report = inspect_image(target, spec["category"], turnaround=True)
        _save(target.with_suffix(".json"), report)
        if not report["eligible"]:
            raise ValueError(f"{label} 검수 보류 · {report['issues'][0]['problem']}")
        reference = target
    return reference


def _can_rebuild(report):
    return (not report["eligible"] and not report["critical"] and report["category"] != "character"
            and any(i["code"] in ("detached", "uv_fragmented", "nonmanifold") for i in report["issues"]))


def _review_mesh(category, output, progress):
    from quality import inspect_model

    job = output / "pixal"
    progress("Pixal3D · 6방향 렌더 및 형상·텍스처·리그 검수")
    with redirect_stdout(_SlotMessages(progress)):
        report = inspect_model(job / "model.glb", category, workdir=job, blender=None, rig=category == "character")
    _save(job / "quality.json", report)
    parts = model_character.affected(report)
    initial_score = report["score"]
    if parts or _can_rebuild(report):
        repair = output / "repair"
        repair.mkdir()
        if parts:
            model_character.prepare(job, repair, parts)
        else:
            raw = json.loads((job / "build.json").read_bytes())["source"]
            (repair / "source.glb").write_bytes(model_character.source_bytes(job, raw))
        _blender(repair, progress, rebuild=category)
        if parts:
            candidate = model_character.restore((job / "model.glb").read_bytes(),
                                                (repair / "parts.glb").read_bytes(), parts)
            (repair / "rebuilt.glb").write_bytes(candidate)
        progress("Blender · 복구한 표면과 재질 재검수")
        with redirect_stdout(_SlotMessages(progress)):
            report = inspect_model(repair / "rebuilt.glb", category, workdir=repair, blender=None,
                                   rig=category == "character", repair=False)
        _save(repair / "quality.json", report)
    if not report["eligible"]:
        raise ValueError("Pixal3D 모델 검수 보류 · " + report["issues"][0]["problem"])
    shutil.copyfile(report["model_path"], output / "reviewed.glb")
    result = {"local_score": report["score"], "rebuilt": (output / "repair").exists()}
    if parts:
        result.update(initial_score=initial_score, recovered_parts=list(parts))
    return result


def _pixal(spec, output, progress):
    category = spec["category"]
    sheet = _art(spec, output, progress)
    progress("Pixal3D · 전역 모델링 대기열에서 3D 생성")
    job = output / "pixal"
    # The existing CLI owns the cross-project GPU mutex and starts ComfyUI on demand.
    command = [sys.executable, "-X", "utf8", "-u", CHARACTER / "pipeline.py", "build",
               "--auto-runtime", "--approve", "--category", category, "--job", job,
               "--sheet", sheet, "--seed", str(spec["seed"])]
    if category == "character":
        command += ["--quality", "high", "--rig"]
    with (output / "pixal.log").open("wb") as log, subprocess.Popen(
            command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)) as result:
        for row in result.stdout:
            log.write(row)
            text = row.decode("utf-8", "replace").strip()
            if text == WAITING:
                progress(WAITING)
            elif text.startswith("Generating "):
                labels = {"body": "전신", "head": "머리", "upper": "상체", "lower": "하체"}
                piece = labels.get(text.removeprefix("Generating ")) if category == "character" else None
                progress(f"Pixal3D · {piece or '모델'} 생성 중")
    if result.returncode:
        raise RuntimeError("Pixal3D 생성 실패 · 작업 폴더의 pixal.log와 로컬 생성 서버를 확인하세요.")
    return _review_mesh(category, output, progress)


def _blender(output, progress, *, rebuild=None):
    from local_runtime import _blender as executable, modeling_slot

    if rebuild == "character":
        script, stage = "model_character_blender.py", "기존 전신에서 부위 복구 및 16관절 재연결"
    elif rebuild:
        script, stage = "model_rebuild.py", "파편화된 표면 복구 및 재질 재투영"
    else:
        script, stage = "model_blender.py", "형상 제작 및 원점 정렬"
    command = [executable(), "-b", "--factory-startup", "--disable-autoexec", "-t", "4",
               "--python-exit-code", "1", "-P", Path(__file__).with_name(script), "--", output]
    if rebuild and rebuild != "character":
        command.append(rebuild)
    notices = _SlotMessages(progress)
    with redirect_stdout(notices), modeling_slot(), (output / "blender.log").open("wb") as log:
        with redirect_stdout(notices.output):
            progress(f"Blender · {stage}")
        result = subprocess.run(command, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                                timeout=300, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    if result.returncode:
        raise RuntimeError("Blender 모델 제작 실패 · 작업 폴더의 blender.log를 확인하세요.")


def generate(spec: dict, output: Path, *, progress=print) -> dict:
    spec = validate(spec)
    output = output.resolve(strict=True)
    if any(output.iterdir()):
        raise FileExistsError("모델은 새로운 작업 폴더에 생성하세요.")
    # A provider runs in its own process. Resolve the existing pipeline from this checkout only.
    if str(CHARACTER) not in sys.path:
        sys.path.insert(0, str(CHARACTER))
    from categories import CATEGORIES
    from quality_glb import preflight

    start = time.monotonic()
    category, method = spec["category"], spec["method"]
    _save(output / "recipe.json", spec)
    metrics = {"method": method, "category": category, "size": spec["size"]}
    if method == "pixal":
        metrics.update(_pixal(spec, output, progress))
    if category == "character":
        (output / "reviewed.glb").replace(output / "candidate.glb")
    else:
        progress("Blender · 모델링 대기열 확인")
        _blender(output, progress)
        metrics.update(json.loads((output / "geometry.json").read_text(encoding="utf-8")))
    progress("GLB · 메시, 내장 재질과 용량 확인")
    candidate = output / "candidate.glb"
    checked = preflight(candidate.read_bytes(), rig=category == "character")
    if (checked["triangles"] > CATEGORIES[category].triangles or checked["invalid_normals"]
            or checked["unreferenced_vertices"]):
        raise ValueError("모델의 면 수, 노멀 또는 정점 연결 상태를 확인하세요.")
    metrics.update({key: checked[key] for key in ("triangles", "materials", "textures", "rig")})
    metrics.update(bytes=candidate.stat().st_size, seconds=round(time.monotonic()-start, 3))
    candidate.replace(output / "model.glb")
    return metrics
