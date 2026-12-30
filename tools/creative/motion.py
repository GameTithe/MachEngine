"""Author in-place motion packs from bounded data, never from Python supplied by the AI."""

import json
import math
import os
import re
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

CLIPS = ("attack", "idle", "walk", "run", "jump")
CONTROLS = {
    # default, min, max
    "weight": (0.5, 0, 1),
    "stride": (1.18, 0.5, 1.45),
    "breath": (0.55, 0, 1),
    "reach": (0.54, 0.35, 0.56),
    "cadence": (1, 0.7, 1.4),
    "idle_seconds": (3, 1, 6),
    "jump_height": (0.45, 0.1, 0.7),
}
_EDITS = {"r_wrist": 0.12, "l_wrist": 0.12, "chest": 25, "head": 25}
TAKE_MAX_BYTES = 4 * 1024**2
_LANDMARKS = ["pelvis", "spine", "neck", "head"] + [
    side + "_" + key
    for group in (("shoulder", "elbow", "wrist", "hand"), ("hip", "knee", "ankle", "toe"))
    for side in ("l", "r")
    for key in group
]


def _number(key, value, lo, hi):
    if type(value) not in (int, float) or not lo <= value <= hi or not math.isfinite(value):
        raise ValueError(f"{key} 범위는 {lo}~{hi}입니다.")
    return value


def read_take(path: Path) -> dict:
    """Accept only a bounded, already extracted MotionLab take. Discard unrelated fields."""
    if not isinstance(path, Path) or not path.is_absolute() or not path.is_file():
        raise ValueError("프로젝트에 등록된 동작을 선택하세요.")
    with path.open("rb") as stream:
        raw = stream.read(TAKE_MAX_BYTES + 1)
    if len(raw) > TAKE_MAX_BYTES:
        raise ValueError("동작 파일은 최대 4 MiB입니다.")
    try:
        data = json.loads(raw.decode("utf-8-sig"))
    except (ValueError, RecursionError) as error:
        raise ValueError("올바른 동작 JSON이 필요합니다.") from error
    if not isinstance(data, dict):
        raise ValueError("MachMotionLab의 animation.pose.json이 필요합니다.")
    names, rows, contacts = (data.get(k) for k in ("names", "joints", "contacts"))
    if (
        not isinstance(names, list)
        or len(names) != len(_LANDMARKS)
        or any(not isinstance(v, str) for v in names)
        or set(names) != set(_LANDMARKS)
    ):
        raise ValueError("MachMotionLab의 20개 관절 이름이 필요합니다.")
    fps = _number("fps", data.get("fps"), 1, 120)
    if not isinstance(rows, list) or not 3 <= len(rows) <= 901 or (len(rows) - 1) / fps > 15:
        raise ValueError("3~901프레임, 15초 이하 동작을 선택하세요.")
    if not isinstance(contacts, list) or len(contacts) != len(rows):
        raise ValueError("프레임 수와 발 접촉 정보가 일치해야 합니다.")
    for row, contact in zip(rows, contacts):
        if (
            not isinstance(row, list)
            or len(row) != len(names)
            or not isinstance(contact, list)
            or len(contact) != 2
        ):
            raise ValueError("각 프레임에는 20개 관절과 양발 접촉 정보가 필요합니다.")
        for probability in contact:
            _number("접촉 확률", probability, 0, 1)
        for xyz in row:
            if not isinstance(xyz, list) or len(xyz) != 3:
                raise ValueError("관절 좌표가 세 개여야 합니다.")
            for v in xyz:
                _number("관절 위치", v, -32, 32)
        joints = dict(zip(names, row))
        for a, b in (
            ("pelvis", "spine"),
            ("spine", "neck"),
            ("neck", "head"),
            ("l_hip", "r_hip"),
            ("l_shoulder", "r_shoulder"),
        ):
            if not 0.01 < math.dist(joints[a], joints[b]) < 1.6:
                raise ValueError("입력 동작의 관절 간격 또는 단위를 확인하세요.")
        for side in ("l_", "r_"):
            for anchor, chain, low, high in (
                ("neck", ("shoulder", "elbow", "wrist", "hand"), 0.18, 1.1),
                ("pelvis", ("hip", "knee", "ankle", "toe"), 0.25, 1.4),
            ):
                points = [joints[anchor], *(joints[side + key] for key in chain)]
                lengths = [math.dist(a, b) for a, b in zip(points, points[1:])]
                if not (
                    min(lengths) > 0.01 and max(lengths) < 1.6 and low < lengths[1] + lengths[2] < high
                ):
                    raise ValueError("입력 동작의 팔·다리 길이 또는 단위를 확인하세요.")
    result = {"fps": fps, "names": names, "joints": rows, "contacts": contacts}
    events = data.get("events", {})
    if not isinstance(events, dict):
        raise ValueError("이벤트 목록을 확인하세요.")
    if "impact" in events:
        at = events["impact"]
        if type(at) is not int or not 0 < at < len(rows) - 1:
            raise ValueError("타격 프레임이 동작 범위를 벗어납니다.")
        result["events"] = {"impact": at}
    return result


def validate(spec: dict) -> dict:
    """Resolve defaults. Only a trusted caller can supply a registered Path object."""
    if not isinstance(spec, dict) or set(spec) - {
        *CONTROLS,
        "style",
        "edits",
        "_source",
        "_palette",
        "_take",
        "_slot",
    }:
        raise ValueError("지원하지 않는 모션 설정입니다.")
    style = spec.get("style", "sword")
    if style not in ("sword", "punch"):
        raise ValueError("sword 또는 punch 공격을 선택하세요.")
    result = {"style": style}
    if "_slot" in spec or "_take" in spec:
        path = spec.get("_take")
        if not isinstance(path, Path) or not path.is_absolute() or spec.get("_slot") not in CLIPS:
            raise ValueError("등록한 동작과 적용할 슬롯을 함께 지정하세요.")
        result.update(_take=path, _slot=spec["_slot"])
    if "_palette" in spec:
        colors = spec["_palette"]
        if (
            not isinstance(colors, dict)
            or set(colors) - {"primary", "secondary", "accent"}
            or any(
                not isinstance(v, str) or not re.fullmatch("#[0-9a-fA-F]{6}", v) for v in colors.values()
            )
        ):
            raise ValueError("로봇 색상은 #RRGGBB 형식입니다.")
        if "_source" not in spec:
            result["_palette"] = colors.copy()
    for key, (default, lo, hi) in CONTROLS.items():
        result[key] = _number(key, spec.get(key, default), lo, hi)
    edits = spec.get("edits", [])
    if not isinstance(edits, list) or len(edits) > 16:
        raise ValueError("보정 키는 최대 16개입니다.")
    result["edits"] = []
    for edit in edits:
        if not isinstance(edit, dict) or set(edit) != {"clip", "channel", "at", "radius", "offset"}:
            raise ValueError("보정 키에 clip, channel, at, radius, offset이 필요합니다.")
        channel = edit["channel"]
        if edit["clip"] not in CLIPS or not isinstance(channel, str) or channel not in _EDITS:
            raise ValueError("보정할 동작 또는 관절을 확인하세요.")
        _number("at", edit["at"], 0, 1)
        _number("radius", edit["radius"], 0.02, 0.5)
        limit = _EDITS[channel]
        offset = edit["offset"]
        if not isinstance(offset, list) or len(offset) != 3:
            raise ValueError("보정 값은 3개입니다.")
        result["edits"].append({**edit, "offset": [_number(channel, v, -limit, limit) for v in offset]})
    if "_source" in spec:
        source = spec["_source"]
        if not isinstance(source, Path) or not source.is_absolute() or source.suffix.lower() != ".glb":
            raise ValueError("등록된 16관절 캐릭터를 선택하세요.")
        if not source.is_file() or not 20 <= source.stat().st_size <= 128 * 1024 * 1024:
            raise ValueError("원본 GLB 크기 또는 등록 상태를 확인하세요.")
        result["_source"] = source
    return result


def generate(spec: dict, output: Path, *, progress=print) -> dict:
    """Write model.glb last so an interrupted bake cannot publish a partial pack."""
    from tools.character.local_runtime import _blender

    spec = validate(spec)
    source = spec.pop("_source", None)
    take = read_take(spec.pop("_take")) if "_take" in spec else None
    output = output.resolve()
    if (output / "model.glb").exists() or (output / "motion.json").exists():
        raise FileExistsError("새 모션 작업 폴더를 사용하세요.")
    progress("16관절 캐릭터에 동작 5종과 손발 IK 적용 중")
    script = Path(__file__).resolve().with_name("motion_lib") / "bake.py"
    with TemporaryDirectory(dir=output) as tmp:
        staging = Path(tmp)
        (staging / "settings.json").write_text(json.dumps(spec, allow_nan=False), encoding="utf-8")
        if take is not None:
            (staging / "take.json").write_text(json.dumps(take, allow_nan=False), encoding="utf-8")
        if source is not None:
            (staging / "rig.glb").write_bytes(source.read_bytes())
        process = subprocess.run(
            [
                _blender(),
                "-b",
                "--factory-startup",
                "--disable-autoexec",
                "-t",
                "3",
                "--python-exit-code",
                "1",
                "-P",
                str(script),
                "--",
                str(staging),
            ],
            capture_output=True,
            check=False,
            timeout=180,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        if process.returncode:
            problem = staging / "error.txt"
            if problem.is_file():
                raise ValueError(problem.read_text(encoding="utf-8"))
            raise RuntimeError("Blender 모션 제작 실패. Blender 5.x 설치와 리그를 확인하세요.")
        report = json.loads((staging / "motion.json").read_text(encoding="utf-8"))
        progress("스켈레톤과 반복 동작 검증 완료")
        os.replace(staging / "motion.json", output / "motion.json")
        os.replace(staging / "model.glb", output / "model.glb")
    return report["metrics"]
