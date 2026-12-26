"""Durable character requests. Only the workbench executes the individual stages."""
import json
from pathlib import Path
from uuid import UUID, uuid4

from PIL import Image, ImageOps

from categories import CATEGORIES
from pipeline import save


class Queue:
    def __init__(self, job):
        self.job = Path(job).resolve()
        self.job.mkdir(exist_ok=True, parents=True)
        self.path = self.job / "queue.json"
        self.items = json.loads(self.path.read_text(encoding="utf8")) if self.path.exists() else []
        recovered = False
        for item in self.items:
            item.setdefault("category", "character")
            if item["status"] == "running":
                item.update(status="pending", stage="재개 대기", retry=True)
                recovered = True
        if recovered:
            save(self.path, self.items)

    def folder(self, item):
        return self.job / "attempts" / UUID(item["id"]).hex

    def add(self, prompt, image, count, category="character"):
        if category not in CATEGORIES:
            raise ValueError("모델 카테고리를 선택하세요.")
        prompt = prompt.strip()
        if not prompt and not image:
            raise ValueError("프롬프트 또는 이미지를 입력하세요.")
        if type(count) is not int or not 1 <= count <= 99:
            raise ValueError("시도 횟수는 1~99 사이의 정수로 입력하세요.")
        # Freeze one reference per request even if the source is replaced mid-batch.
        reference = ""
        if image:
            target = self.job / "inputs" / (uuid4().hex + ".png")
            target.parent.mkdir(exist_ok=True)
            with Image.open(image) as original:
                ImageOps.exif_transpose(original).convert("RGBA").save(target)
            reference = str(target)
        added = []
        for attempt in range(1, count + 1):
            item = dict(id=uuid4().hex, category=category, prompt=prompt, image=reference, name=Path(image).name if image else "",
                        attempt=attempt, count=count, status="pending", stage="대기", error="")
            self.folder(item).mkdir(parents=True)
            added.append(item)
        save(self.path, self.items + added)
        self.items.extend(added)
        return added

    def update(self, item, **changes):
        index = self.items.index(item)
        updated = self.items.copy()
        updated[index] = {**item, **changes}
        save(self.path, updated)
        self.items[index].update(changes)

    def remove(self, item):
        if item["status"] == "running":
            raise ValueError("생성 중인 작업은 삭제할 수 없습니다.")
        retained = self.items.copy()
        retained.remove(item)
        save(self.path, retained)
        self.items[:] = retained

    def retry(self, item):
        if item["status"] != "failed":
            raise ValueError("실패한 작업만 다시 시도할 수 있습니다.")
        self.update(item, status="pending", error="", stage="재개 대기", retry=True)


def commands(item, folder, project, assetcook):
    """Yield pipeline.py arguments. Each attempt owns immutable inputs and outputs."""
    category = item.get("category", "character")
    if category not in CATEGORIES:
        raise ValueError("알 수 없는 모델 카테고리입니다.")
    profile = CATEGORIES[category]
    concept = folder / "concept.png"
    sheet = folder / "sheet.png"
    if not all((folder / name).is_file() for name in ("build.json", "model.glb", "preview.png")):
        if not sheet.is_file():
            if not item["prompt"]:
                concept = Path(item["image"])
            elif not concept.is_file():
                args = ["concept", "--category", category, "--provider", "codex", "--prompt=" + item["prompt"],
                        "--output", str(concept)]
                if item["image"]:
                    args.extend(["--reference", item["image"]])
                yield "원화 생성", args
            yield "4면 생성", ["turnaround", "--category", category, "--provider", "codex", "--approve",
                             "--reference", str(concept), "--output", str(sheet)]
        seed = int(item["id"][:16], 16)
        args = ["build", "--category", category, "--sheet", str(sheet), "--job", str(folder),
                "--approve", "--auto-runtime", "--seed", str(seed)]
        if profile.humanoid:
            args.extend(["--quality", "high", "--rig"])
        if item.get("retry"):
            args.append("--retry")
        yield "3D 생성", args
    if project:
        yield "프로젝트 등록", ["publish", "--job", str(folder), "--project", str(project),
                              "--assetcook", str(assetcook), "--approve"]
