"""Create a project-independent VFX asset with the local MachFX toolchain."""
import json
from pathlib import Path
import re
import sys
import tempfile

if __package__:
    from . import fx_graph
else:
    import fx_graph

# Natural duration, combat event, primary sRGB colour, vertical pivot (metres).
STYLES = {
    "slash": (0.50, "attack_started", "#29E9DB", 1.15),
    "burst": (0.60, "hit", "#51CBFF", 1.05),
    "lightning": (0.70, "hit", "#628EFF", 0),
    "aura": (1.60, "startup", "#60F2CF", 0),
    "fire": (1.00, "hit", "#FF6629", 0),
    "custom": (0.80, "hit", "#29E9DB", 0),
}
BINDING = ("trigger", "offset", "scale", "loop")


def _in_range(value, low, high):
    return type(value) in (int, float) and low <= value <= high


def validate(spec: dict) -> dict:
    """Only custom art direction accepts text, never paths, graphs or executable inputs."""
    if not isinstance(spec, dict) or not spec.keys() <= {
        "style", "duration", "color", "accent", "intensity", "density", "seed", "arc", "tilt", "prompt", *BINDING,
    }:
        raise ValueError("지원하는 이펙트 설정만 지정하세요.")
    style = spec.get("style", "slash")
    if not isinstance(style, str) or style not in STYLES:
        raise ValueError("이펙트 스타일을 확인하세요.")
    seconds, event, color, pivot = STYLES[style]
    result = dict(style=style, color=color, accent="#FFBF54", duration=seconds, intensity=1, density=1,
                  seed=26041, trigger=event, scale=1, loop=False)
    if style == "slash":
        result.update(arc=158, tilt=24)
    elif "arc" in spec or "tilt" in spec:
        raise ValueError("arc와 tilt는 slash에만 적용할 수 있습니다.")
    result.update(spec)
    if style == "custom":
        prompt = spec.get("prompt")
        if (not isinstance(prompt, str) or not prompt.strip() or len(prompt) > 1600
                or any(ord(c) < 32 and c not in "\t\r\n" for c in prompt)):
            raise ValueError("맞춤 이펙트 연출 설명을 1~1600자로 지정하세요.")
        result["prompt"] = prompt.strip()
    elif "prompt" in spec:
        raise ValueError("맞춤 이펙트에서만 연출 설명을 전달할 수 있습니다.")
    for key in ("color", "accent"):
        if not isinstance(result[key], str) or not re.fullmatch(r"#[0-9a-fA-F]{6}", result[key]):
            raise ValueError("이펙트 색상은 #RRGGBB 형식으로 지정하세요.")
        result[key] = result[key].upper()
    if type(result["seed"]) is not int or not 0 <= result["seed"] <= 2**31 - 1:
        raise ValueError("이펙트 시드는 0~2147483647 사이 정수여야 합니다.")
    for key, low, high in (("duration", 0.15, 3), ("intensity", 0.25, 2), ("density", 0.25, 2),
                           ("scale", 0.1, 5), ("arc", 65, 220), ("tilt", -60, 60)):
        if key in result and not _in_range(result[key], low, high):
            raise ValueError(f"이펙트 {key} 값은 {low}~{high} 사이여야 합니다.")
    if result["trigger"] not in ("startup", "attack_started", "hit", "death"):
        raise ValueError("이펙트 발동 조건을 확인하세요.")
    if type(result["loop"]) is not bool or (result["loop"] and result["trigger"] != "startup"):
        raise ValueError("시작 이펙트만 반복할 수 있습니다.")
    # Scale a hand-level effect about the grip, rather than moving it above the actor's head.
    offset = result.setdefault("offset", [0, 0, pivot * (1 - result["scale"])])
    if not isinstance(offset, list) or len(offset) != 3 or not all(_in_range(v, -1000, 1000) for v in offset):
        raise ValueError("이펙트 위치는 월드 좌표 X, Y, Z 각각 -1000~1000m 범위로 지정하세요.")
    return result


def _custom(author, effect, options, folder, progress):
    # Only art direction goes to the single-use restricted MCP session. No project or references.
    direction = {key: options[key] for key in ("prompt", "color", "accent", "intensity", "density",
                                              "duration", "seed", "trigger")}
    brief = ("Create an original effect facing -Z, Y up, at metre scale. Use the exact requested "
             "duration in seconds and seed, time_scale 1. Include editable controls. Use bright core "
             "gradients and soft falloff, no crosses or stars. No volume or post_effect nodes. "
             "Avoid filenames, paths or prompt text in metadata. "
             + json.dumps(direction, ensure_ascii=False))

    def update(stage, *args, **kwargs):
        if not args or args[0] == 0:
            progress(stage)

    review = author.generate(folder, brief, progress=update)
    info, data = effect.revision(folder, review["revision"])
    seconds = info["wall_duration"]
    doc = json.loads(data)
    # Keep key timings and all artist controls intact if the model chose another timeline.
    speed = doc.get("time_scale", 1) * seconds / options["duration"]
    tuned = effect.edit(data, speed=speed, seed=options["seed"])
    return json.loads(tuned), doc["duration"] * (info["peak"] / info["fps"]) / seconds


def generate(spec: dict, output: Path, *, progress=print) -> dict:
    options = validate(spec)
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "vfx"))
    try:
        import effect
        import registry
        if options["style"] == "custom":
            import author
    finally:
        sys.path.pop(0)
    output = Path(output).absolute()
    registry.check_path(output)
    output.mkdir(exist_ok=True, parents=True)
    if any(output.iterdir()):
        raise ValueError("빈 이펙트 작업 폴더가 필요합니다.")
    progress("AetherFX · 레이어와 키프레임 생성")
    with tempfile.TemporaryDirectory(dir=output) as scratch:
        folder = Path(scratch)
        path = folder / "effect.json"
        if options["style"] == "custom":
            doc, sample = _custom(author, effect, options, folder, progress)
        else:
            # run_tools loads a local document before dispatching its isolated batch.
            path.write_bytes(registry.encoded(dict(name="Draft", schema_version="0.1.0", duration=1,
                                                   layers=[], nodes=[], seed=0)))
            *_, doc = effect.run_tools(folder, *fx_graph.commands(options), ("get_effect_json", {}))
            sample = fx_graph.PREVIEW[options["style"]]
        effect.profile(doc)
        if any(node["type"] in ("volume", "post_effect") for node in doc["nodes"]):
            raise ValueError("마하 DX12에서 재생할 수 없는 이펙트 노드가 있습니다.")
        data = registry.encoded(doc)
        if len(data) > registry.MAX_EFFECT:
            raise ValueError("이펙트 원본 용량이 4 MiB를 초과합니다.")
        path.write_bytes(data)

        progress("AetherFX · 고정 틱 재생과 렌더 검사")
        # AetherFX projects decals only when a ground surface exists.
        has_decal = any(node["type"] == "decal" for node in doc["nodes"])
        settings = dict(ground_plane=has_decal, ground_albedo=0, grid=False,
                        background=[0, 0, 0, 1], supersample=2)
        preview = dict(path="preview.png", width=640, height=400, time=sample, settings=settings)
        loaded, timeline, simulation, frame = effect.run_tools(
            folder, ("get_timeline", {}), ("simulate", {"fixed_dt": 1/60}), ("render_frame", preview))
        stats = simulation["statistics"]
        coverage = frame["image_stats"]["coverage"]
        # The workbench selects its peak without a ground plane. A delayed decal may be invisible there.
        if not coverage and has_decal and options["style"] == "custom":
            for fraction in (.375, .625, .125, .875):
                preview["time"] = fraction * doc["duration"]
                _, frame = effect.run_tools(folder, ("render_frame", preview))
                coverage = frame["image_stats"]["coverage"]
                if coverage:
                    break
        dropped = sum(system["dropped"] for system in stats["systems"])
        if abs(timeline["wall_duration"] - options["duration"]) > 1e-4:
            raise ValueError("이펙트 재생 시간이 요청한 길이와 다릅니다.")
        if dropped or coverage <= 0 or not effect.complete_png(folder / "preview.png"):
            raise ValueError("이펙트 검수 실패 · 파티클 누락 또는 빈 미리보기입니다.")
        (folder / "preview.png").rename(output / "preview.png")
        path.rename(output / "effect.json")
    return dict(binding={key: options[key] for key in BINDING}, sha256=registry.sha(data),
                name=doc["name"], nodes=len(doc["nodes"]), layers=len(doc.get("layers", [])),
                duration=timeline["wall_duration"], coverage=coverage,
                spawned=stats["total_spawned"], dropped=dropped, warnings=loaded["diagnostics"]["warnings"])
