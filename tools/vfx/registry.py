"""Atomic publication of an approved effect. The project never owns the prompt or preview."""
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import tempfile

MAX_EFFECT = 4 * 1024 * 1024
MAX_MANIFEST = 64 * 1024
TRIGGERS = {"startup": "시작 · 월드 원점", "attack_started": "공격 시작 · 공격자",
            "hit": "명중 · 대상", "death": "사망 · 대상"}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def encoded(value):
    return (json.dumps(value, ensure_ascii=False, allow_nan=False, indent=2) + "\n").encode()


def _unique(fields):
    obj = dict(fields)
    if len(fields) != len(obj):
        raise ValueError("JSON에 중복된 필드가 있습니다.")
    return obj


def parse(data):
    return json.loads(data.decode("utf-8"), object_pairs_hook=_unique)


def check_path(path):
    # resolve()를 먼저 호출하면 사용자가 의도한 루트와 프로젝트 안의 접합점을 구별할 수 없다.
    for part in [*reversed(path.parents), path]:
        try:
            info = part.lstat()
        except FileNotFoundError:
            break
        if (stat.S_ISLNK(info.st_mode) or
                getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError(f"링크나 접합점 경유 경로는 사용할 수 없습니다. {part}")


def read(path, limit=MAX_EFFECT):
    check_path(path)
    if not path.is_file():
        raise ValueError(f"파일을 찾지 못했습니다. {path.name}")
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError(f"{path.name} 파일이 {limit:,} 바이트를 넘습니다.")
    return data


def atomic_write(path, data):
    check_path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, suffix=".tmp", delete=False) as tmp:
        temp = Path(tmp.name)
        try:
            tmp.write(data)
            tmp.flush()
            os.fsync(tmp.fileno())
            tmp.close()
            check_path(path)
            temp.replace(path)
        finally:
            tmp.close()
            temp.unlink(missing_ok=True)


@contextmanager
def exclusive(path):
    check_path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a+b") as file:
        try:
            if os.name == "nt":
                import msvcrt
                file.seek(0)
                msvcrt.locking(file.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise RuntimeError("다른 이펙트 작업이 진행 중입니다. 잠시 후 다시 시도하세요.") from None
        yield


def number(value, low, high):
    return type(value) in (int, float) and low <= value <= high


def validate(entries):
    if not isinstance(entries, list) or len(entries) > 32:
        raise ValueError("프로젝트 하나에 최대 32개 이펙트를 등록할 수 있습니다.")
    ids = set()
    for item in entries:
        if not isinstance(item, dict) or item.keys() != {
                "id", "sha256", "trigger", "offset", "scale", "loop", "enabled"}:
            raise ValueError("이펙트 목록의 필드를 확인하세요.")
        name, offset, trigger = item["id"], item["offset"], item["trigger"]
        if not isinstance(name, str) or not re.fullmatch("[A-Za-z0-9_-]{1,64}", name) or name in ids:
            raise ValueError("ID는 영문, 숫자, _, - 조합의 중복 없는 1~64자입니다.")
        ids.add(name)
        if not isinstance(item["sha256"], str) or not re.fullmatch("[0-9a-f]{64}", item["sha256"]):
            raise ValueError(f"{name}의 SHA-256 값이 잘못되었습니다.")
        if not isinstance(trigger, str) or trigger not in TRIGGERS:
            raise ValueError("시작, 공격 시작, 명중, 사망 중 한 가지를 선택하세요.")
        if type(item["loop"]) is not bool or type(item["enabled"]) is not bool:
            raise ValueError(f"{name}의 반복과 사용 설정을 확인하세요.")
        if item["loop"] and trigger != "startup":
            raise ValueError("반복은 시작 트리거에서만 사용할 수 있습니다.")
        if not number(item["scale"], 0.01, 100):
            raise ValueError("크기는 0.01~100 사이의 값이어야 합니다.")
        if not isinstance(offset, list) or len(offset) != 3 or not all(number(v, -1000, 1000) for v in offset):
            raise ValueError("X, Y, Z 위치는 각각 -1000~1000미터 사이의 값이어야 합니다.")


class Registry:
    def __init__(self, project):
        self.project = Path(os.path.abspath(project))
        marker = self.project / "project.maha.json"
        check_path(marker)
        if not marker.is_file():
            raise ValueError("project.maha.json이 있는 마하 프로젝트를 선택하세요.")
        self.folder = self.project / "assets" / "vfx"
        self.manifest = self.folder / "manifest.json"
        key = os.path.normcase(str(self.project.resolve()))
        self.work = Path.home() / "MachAI" / "VFXWorkbench" / sha(key.encode())[:20]
        check_path(self.work)
        if self.work.is_relative_to(self.project):
            raise ValueError("이펙트 작업 폴더는 프로젝트 밖에 있어야 합니다.")

    def snapshot(self):
        check_path(self.manifest)
        if not self.manifest.exists():
            return [], sha(b"")
        data = read(self.manifest, MAX_MANIFEST)
        obj = parse(data)
        if (not isinstance(obj, dict) or obj.keys() != {"version", "effects"} or
                type(obj["version"]) is not int or obj["version"] != 1):
            raise ValueError("지원하지 않는 이펙트 목록입니다. 기존 파일은 보존됩니다.")
        validate(obj["effects"])
        return obj["effects"], sha(data)

    def effect(self, item):
        validate([item])
        data = read(self.folder / (item["sha256"] + ".json"))
        if sha(data) != item["sha256"]:
            raise ValueError(f"{item['id']} 원본이 변경되었습니다.")
        return data

    def update(self, expected, name, *, data=None, enabled=None, **binding):
        """Replace a binding, toggle it, or unbind. Never remove shared content."""
        with exclusive(self.work / "publish.lock"):
            entries, current = self.snapshot()
            if current != expected:
                raise RuntimeError("다른 창에서 목록을 변경했습니다. 새로고침 후 다시 시도하세요.")
            index = next((i for i, x in enumerate(entries) if x["id"] == name), len(entries))
            if data is not None:
                if not data or len(data) > MAX_EFFECT:
                    raise ValueError("이펙트 원본은 최대 4 MiB입니다.")
                entry = dict(binding, id=name, sha256=sha(data), enabled=True if enabled is None else enabled)
                entries[index:index + 1] = [entry]
                validate(entries)
                target = self.folder / (entry["sha256"] + ".json")
                check_path(target)
                if target.exists():
                    self.effect(entry)
                else:
                    atomic_write(target, data)
            elif index == len(entries):
                raise ValueError("등록된 이펙트를 선택하세요.")
            elif enabled is None:
                entries.pop(index)
            else:
                entries[index]["enabled"] = enabled
                if enabled:
                    self.effect(entries[index])
            validate(entries)
            content = encoded({"version": 1, "effects": entries})
            if len(content) > MAX_MANIFEST or self.snapshot()[1] != current:
                raise RuntimeError("이펙트 목록을 갱신하지 못했습니다. 목록을 새로고침하세요.")
            atomic_write(self.manifest, content)
            return entries
