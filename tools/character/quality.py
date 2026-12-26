"""Generation quality gates. Repairs are staged independently of the source model."""
from pathlib import Path
import json
import os
import struct
import subprocess
import tempfile

from PIL import Image, ImageFilter

from categories import CATEGORIES
from local_runtime import _blender, modeling_slot
import quality_glb
import quality_review


VIEWS = ("front", "left", "back", "right", "top", "bottom")
INVALID = (ValueError, OSError, LookupError, AttributeError, TypeError, OverflowError,
           RecursionError, struct.error, Image.DecompressionBombError, SyntaxError)


def _report(category, stage):
    return {"category": category, "stage": stage, "issues": [], "metrics": {}, "repairs": []}


def _issue(report, code, problem, penalty=0, *, part="body", critical=False, action=None):
    if report["stage"] == "sheet":
        part, action = "sheet", "regenerate_sheet"
    elif report["stage"] == "image":
        part, action = "image", "revise_image"
    elif not action:
        action = "regenerate_part" if part != "body" else "regenerate"
    report["issues"].append(dict(code=code, severity="critical" if critical else "warning",
                                 part=part, problem=problem, action=action, penalty=penalty))


def _local_score(report):
    # A defect on several pieces should have one weight, independent of mesh count.
    penalties = {}
    for i in report["issues"]:
        penalties[i["code"]] = max(i["penalty"], penalties.get(i["code"], 0))
    return max(0, 100 - sum(penalties.values()))


def _critical(report):
    return any(i["severity"] == "critical" for i in report["issues"])


def _finish(report, paths, reference, visual, prompt, style):
    report["local_score"] = score = _local_score(report)
    review = report["visual"] = {"requested": bool(visual), "status": "skipped"}
    if visual and not _critical(report):
        try:
            data = quality_review.review(paths, report["category"], report["stage"], reference, prompt,
                                         style=style)
            values = [data[k] for k in quality_review.AXES]
            # A single broken dimension cannot be hidden by three excellent scores.
            rating = min(round(sum(values) / len(values)), min(values) + 15)
            score = min(score, rating)
            review.update(status="complete", score=rating, **{k: data[k] for k in quality_review.AXES})
            for defect in data["issues"]:
                part = defect["part"] if CATEGORIES[report["category"]].humanoid else "body"
                _issue(report, "visual_defect", defect["problem"], part=part)
                report["issues"][-1]["severity"] = defect["severity"]
            if rating < 80 and not data["issues"]:
                _issue(report, "visual_score", "시각 검증 점수가 낮습니다. 참조 원화와 형태·색을 비교하세요.")
        except INVALID + (subprocess.SubprocessError, RuntimeError) as error:
            review["status"] = "unavailable"
            _issue(report, "visual_unavailable", str(error) if isinstance(error, quality_review.ReviewUnavailable)
                   else "ChatGPT 시각 검증을 완료하지 못했습니다. 다시 검증하세요.", critical=True)
            report["issues"][-1]["action"] = "review"
    # Recovery consumers can take the first issue without preferring an incidental
    # boundary advisory over a confirmed visual problem on another part.
    report["issues"].sort(key=lambda i: ({"critical": 0, "warning": 1, "info": 2}[i["severity"]],
                                        -max(i["penalty"], 18 if i["code"].startswith("visual") else 0)))
    critical = _critical(report)
    report.update(score=score, critical=critical, eligible=not critical and score >= 80,
                  status=("blocked" if critical else "approved" if score >= 90 else
                          "usable" if score >= 80 else "repair" if score >= 65 else "regenerate"))
    return report


def _four_views(report, mask):
    w, h = mask.size
    if w < h or w < 256:
        _issue(report, "sheet_size", "가로로 긴 4면도 한 장을 생성하세요.", 100, critical=True)
        return
    occupied, _ = mask.getprojection()
    # Match the exact profile-specific search interval used by pipeline.views.
    human = CATEGORIES[report["category"]].humanoid
    radius = w//32 if human else w//10
    edges = [0]
    for center in (w//4, w//2, 3*w//4):
        gap = min((x for x in range(center-radius, center+radius+1) if not occupied[x]),
                  key=lambda x: abs(x-center), default=None)
        if gap is None:
            _issue(report, "joined_views", "네 방향을 겹치지 않게 나누고 칸마다 투명 여백을 두세요.",
                   40, critical=True)
            return
        edges.append(gap)
    edges.append(w)
    boxes = []
    for start, end in zip(edges, edges[1:]):
        bounds = mask.crop((start, 0, end, h)).filter(ImageFilter.MedianFilter(5)).getbbox()
        if bounds:
            x, y, r, b = bounds
            if b-y >= h/4 or (not human and r-x >= (end-start)/3 and b-y >= 8):
                boxes.append([x+start, y, r+start, b])
    report["metrics"]["views"] = boxes
    if len(boxes) != 4:
        _issue(report, "missing_view", "네 칸에 각각 충분히 큰 정면·좌·후면·우 이미지를 배치하세요.",
               60, critical=True)
        return
    heights = [b-y for x, y, r, b in boxes]
    bases = [b for x, y, r, b in boxes]
    spread = max(max(heights)-min(heights), max(bases)-min(bases)) / max(heights)
    report["metrics"]["alignment_error"] = round(spread, 4)
    if spread > 0.08:
        _issue(report, "alignment", "4면의 크기와 아래쪽 기준선을 일치시키세요.", 25, critical=spread > 0.2)


def inspect_image(path, category, *, turnaround=False, reference=None, visual=False,
                  expected_prompt="", style=None):
    """Check framing before a GPU job; optional visual checks are explicitly requested."""
    report = _report(category, "sheet" if turnaround else "image")
    if category not in CATEGORIES:
        raise ValueError("Unknown category")
    try:
        with quality_review.read_image(path) as source:
            if min(source.size) < 64:
                raise ValueError("Unsupported image size")
            alpha = source.getchannel("A")
        w, h = alpha.size
        mask = alpha.point(lambda a: 255 if a >= 100 else 0)
        bounds = mask.filter(ImageFilter.MedianFilter(3)).getbbox()
        coverage = mask.histogram()[255] / (w*h)
        opaque = alpha.getextrema()[0] == 255
        report["metrics"].update(dimensions=[w, h], transparent=not opaque, bounds=bounds,
                                 coverage=round(coverage, 4))
        if not bounds or coverage < 0.001:
            _issue(report, "empty_image", "투명 영역에 가려지지 않은 뚜렷한 대상을 그리세요.", 100, critical=True)
        elif opaque or coverage > 0.995:
            # A user photograph can guide a turnaround, but cannot be split into parts.
            _issue(report, "opaque_background", "배경을 투명하게 생성하세요.", 45 if turnaround else 15,
                   critical=turnaround)
        else:
            x, y, r, b = bounds
            if min(x, y, w-r, h-b) <= 0:
                _issue(report, "cropped", "피사체가 잘리지 않도록 가장자리에 투명 여백을 두세요.",
                       40, critical=True)
            elif min(x, y, w-r, h-b) < min(w, h)*0.005:
                _issue(report, "tight_margin", "가장자리 여백을 조금 더 넓히세요.", 4)
            if turnaround:
                _four_views(report, mask)
    except INVALID:
        _issue(report, "image_invalid", "읽을 수 있는 64픽셀 이상, 3200만 화소 이하 이미지를 선택하세요.",
               100, critical=True)
    return _finish(report, [path], reference, visual, expected_prompt, style)


def _part(name):
    key = name.split(".")[0].lower()
    return "hands" if key == "hand" else key if key in quality_review.PARTS else "body"


def _geometry(category, metrics, budget):
    report = _report(category, "model")
    report["metrics"] = metrics
    profile = CATEGORIES[category]
    length = 1.8 if profile.humanoid else profile.static_size
    extent = metrics["dimensions"][2] if profile.humanoid else max(metrics["dimensions"])
    if abs(extent - length) > length * 0.02:
        _issue(report, "scale", f"카테고리 크기 {length:g} m에 맞게 비율을 조정하세요.", 30,
               critical=not 0.5 * length <= extent <= 2 * length)
    if min(metrics["dimensions"]) < 1e-6:
        _issue(report, "flat_mesh", "입체 모델의 깊이가 없습니다. 옆면을 확인하세요.", 50, critical=True)
    if max(map(abs, metrics["pivot"])) > length * 0.025:
        _issue(report, "pivot", "모델 중심과 바닥 중앙 원점을 맞추세요.", 22)
    if metrics["untextured"]:
        _issue(report, "texture_missing", "기본색 텍스처가 없는 재질을 확인하세요.", 35)
    if any(max(size) < 128 for size in metrics.get("texture_sizes", [])):
        _issue(report, "texture_small", "낮은 텍스처 해상도에서 세부 색상이 유지되는지 확인하세요.", 4)
    if metrics["triangles"] > budget:
        _issue(report, "triangle_budget", f"삼각형 수를 {budget}개 이하로 줄이세요.", 25,
               critical=metrics["triangles"] > budget * 2)
    # Blender can silently discard faces with repeated indices before BMesh sees them.
    imported = sum(m["triangles"] for m in metrics["meshes"].values())
    if imported != metrics["triangles"]:
        _issue(report, "triangle_mismatch", "가져오면서 면 수가 달라졌습니다. 손상된 면을 다시 생성하세요.",
               50, critical=True)
    for name in metrics["invalid_normal_meshes"]:
        _issue(report, "invalid_normals", "길이가 잘못된 노멀을 다시 계산하세요.", 40, part=_part(name), critical=True)
    if metrics["unreferenced_vertices"]:
        _issue(report, "loose_vertices", "참조되지 않는 정점을 정리하세요.", 7)
    for name, data in metrics["meshes"].items():
        part, count = _part(name), data["triangles"]
        if data["area"] <= 1e-10 or data["degenerate"]:
            _issue(report, "degenerate", "면적이 없는 삼각형을 정리하세요.", 40, part=part, critical=True)
        if data["inverted"] or data["inconsistent_edges"] > 0.01 * data["edges"]:
            _issue(report, "winding", "면 방향과 바깥쪽 노멀을 일치시키세요.", 30, part=part,
                   critical=data["inverted"])
        if data["detached"] or data.get("debris_faces", 0) > count * 0.4:
            _issue(report, "detached", "다른 표면과 떨어진 메시 조각을 확인하세요.", 22, part=part)
        if data["multi_edges"] > 0.01 * data["edges"]:
            _issue(report, "nonmanifold", "한 모서리에 겹친 면이 많습니다.", 22, part=part)
        # Pixal bakes and decimation split open edges along UV charts. Report this
        # heuristic lightly; disconnected anatomical seams are checked separately.
        if data["boundary_edges"] > 0.1 * data["edges"]:
            _issue(report, "boundary", "열린 경계가 많습니다. 구멍 또는 UV 경계를 확인하세요.", 4, part=part)
        if data.get("collapsed_uv", 0) > 0.01 * count:
            _issue(report, "uv_collapsed", "면적이 없는 UV 좌표를 다시 펴세요.", 25, part=part)
        if data.get("outside_uv", 0) > 0.03 * count:
            _issue(report, "uv_range", "UV가 텍스처 범위를 벗어납니다.", 10, part=part)
        if data.get("uv_islands", 0) > max(100, 0.2 * count):
            _issue(report, "uv_fragmented", "UV가 지나치게 분리됐습니다. 표면 표현을 단순화하세요.", 24, part=part)
    for joint, contacts in metrics["seams"].items():
        if not contacts:
            _issue(report, "seam", f"{joint} 부위가 접합되지 않았습니다.", 50,
                   part=_part(joint.split("/")[-1]), critical=True)
    return report


def _run_blender(blender, tmp, source, *args):
    script = Path(__file__).with_name("quality_blender.py").resolve()
    subprocess.run([blender, "-b", "--factory-startup", "--disable-autoexec", "-t", "4",
                    "--python-exit-code", "1", "-P", script, "--", "--input", source, "--out", tmp, *args],
                   cwd=tmp, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT,
                   timeout=300, check=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def _audit(category, source, raw, budget, tmp, blender, repair):
    args = ["--budget", str(budget)]
    if repair:
        args.append("--repair")
    if raw["invalid_normals"]:
        args.append("--normals")
        (tmp / "normals.json").write_text(json.dumps(raw["invalid_normal_meshes"]), encoding="utf8")
    if raw["unreferenced_vertices"]:
        args.append("--loose")
    if not CATEGORIES[category].humanoid:
        args.extend(["--size", str(CATEGORIES[category].static_size)])
    _run_blender(blender, tmp, source, *args)
    stats = json.loads((tmp / "analysis.json").read_text(encoding="utf8"))
    repairs = stats.pop("repairs", [])
    return _geometry(category, {**raw, **stats, "budget": budget}, budget), repairs


def _candidate(report, repairs, category, tmp, budget, blender, source):
    original = report["metrics"]
    if any(i["code"] == "triangle_mismatch" for i in report["issues"]):
        return None
    candidate = tmp / "candidate.glb"
    try:
        data = candidate.read_bytes()
        raw = quality_glb.preflight(data, original["rig"])
        if (any(original[key] != raw[key] for key in ("joints", "materials", "texture_ids"))
                or not quality_glb.same_bindings(source, data)):
            return None
        if "triangle_budget" in repairs:
            if not 0.95 * budget <= raw["triangles"] <= budget:
                return None
        elif not any(fix.endswith(":degenerate_faces") for fix in repairs):
            if raw["triangles"] != original["triangles"]:
                return None
        checked, _ = _audit(category, candidate, raw, budget, tmp, blender, False)
        if _critical(checked) or _local_score(checked) <= _local_score(report):
            return None
        previous = {(i["code"], i["part"]) for i in report["issues"]}
        if any(i["penalty"] >= 20 and (i["code"], i["part"]) not in previous for i in checked["issues"]):
            return None
        checked["repairs"] = repairs
        checked["before"] = {"issues": report["issues"], "score": _local_score(report)}
        return checked
    except INVALID + (subprocess.SubprocessError,):
        return None


def inspect_model(path, category, *, workdir, blender, reference=None, visual=False,
                  repair=True, triangles=None, rig=None, expected_prompt="", style=None):
    """Return a report and a validated candidate path. Never replace the input GLB."""
    profile = CATEGORIES[category]
    budget = profile.triangles if triangles is None else triangles
    report = _report(category, "model")
    report.update(model_path=str(path), renders=[])
    try:
        source = quality_review.local_file(path, quality_glb.MAX_BYTES)
        data = source.read_bytes()
        raw = quality_glb.preflight(data, False if not profile.humanoid else rig)
    except INVALID as error:
        code = "glb_invalid"
        problem = "GLB 파일과 메시·재질·골격 데이터를 확인하세요."
        if isinstance(error, quality_glb.InvalidAsset):
            code, problem = error.code, str(error)
        _issue(report, code, problem, 100, critical=True)
        return _finish(report, [], reference, visual, expected_prompt, style)

    try:
        workdir = Path(workdir).resolve()
        workdir.mkdir(exist_ok=True, parents=True)
        if not blender or blender == "blender":
            blender = _blender()
        elif not Path(blender).is_absolute() or not Path(blender).is_file():
            raise ValueError("Expected a local Blender executable")
        with tempfile.TemporaryDirectory(dir=workdir) as folder, modeling_slot():
            tmp = Path(folder)
            checked = tmp / "model.glb"
            checked.write_bytes(data)
            report, fixes = _audit(category, checked, raw, budget, tmp, blender, repair)
            report.update(model_path=str(source), renders=[])
            if fixes:
                candidate = _candidate(report, fixes, category, tmp, budget, blender, data)
                if candidate:
                    report = candidate
                    checked = tmp / "candidate.glb"
                else:
                    report["metrics"]["repair_rejected"] = True

            _run_blender(blender, tmp, checked, "--render")
            for view in VIEWS:
                with Image.open(tmp / (view + ".png"), formats=["PNG"]) as image:
                    image.verify()
            output = Path(tempfile.mkdtemp(prefix="review-", dir=workdir))
            if report["repairs"]:
                checked.replace(output / "repaired.glb")
                report["model_path"] = str(output / "repaired.glb")
            report["renders"] = [str((tmp / (v + ".png")).replace(output / (v + ".png"))) for v in VIEWS]
    except INVALID + (subprocess.SubprocessError,):
        report.update(model_path=str(source), renders=[], repairs=[])
        _issue(report, "blender_audit", "Blender 메시 검사와 6방향 렌더링을 확인하세요.", 100,
               critical=True, action="review")
    return _finish(report, report["renders"], reference, visual, expected_prompt, style)
