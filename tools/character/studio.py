"""Standalone character workbench. The pipeline subprocess owns all GPU and network I/O."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from PIL import Image, ImageTk
from pipeline import STAGES, save, views
from workbench import Studio


class ManualStudio:
    def __init__(self, root, job, project=None, assetcook="assetcook"):
        self.root, self.job = root, job.resolve()
        self.project, self.assetcook = project, assetcook
        self.job.mkdir(exist_ok=True, parents=True)
        self.state = self.job / "design.json"
        self.inputs = json.loads(self.state.read_text(encoding="utf8")) if self.state.exists() else {}
        self.process = None
        root.title("Mach · 캐릭터 생성 · ChatGPT    /    " + self.job.name)
        root.protocol("WM_DELETE_WINDOW", self.close)
        self.picture = tk.Label(root, bg="#202630", fg="white", text="원화 또는 4면도를 불러오세요")
        self.picture.pack(fill="both", expand=True)
        panel = ttk.Frame(root, padding=10)
        panel.pack(fill="x")
        self.prompt = ttk.Entry(panel)
        self.prompt.pack(fill="x", pady=4)
        self.prompt.insert(0, self.inputs.get("prompt", ""))
        self.prompt.bind("<KeyRelease>", self.save_prompt)
        self.buttons = []

        def row(actions):
            line = ttk.Frame(panel)
            line.pack(fill="x", pady=3)
            for label, fn in actions:
                button = ttk.Button(line, text=label, command=fn)
                button.pack(side="left", padx=2, expand=True, fill="x")
                self.buttons.append(button)
            return line

        row([("원화 열기", lambda: self.pick("concept")),
             ("새 원화 생성", lambda: self.art("concept")),
             ("피드백 반영", lambda: self.art("concept", edit=True)),
             ("원화 승인 · 4면 생성", lambda: self.art("sheet"))])
        row([("4면도 열기", lambda: self.pick("sheet")),
             ("4면도 보기", lambda: self.show("sheet")),
             ("머리 상세 생성", lambda: self.art("head")),
             ("손 상세 생성", lambda: self.art("hands"))])
        row([("머리 상세도 열기", lambda: self.pick("head")),
             ("손 상세도 열기", lambda: self.pick("hands")),
             ("선택한 원화 보기", lambda: self.show("concept"))])
        line = row([("승인 · 3D 생성 / 재개", self.build),
                    ("결과 보기", lambda: self.show("preview")),
                    ("승인 · 프로젝트 등록", self.publish)])
        self.quality = ttk.Combobox(line, values=list(STAGES), state="readonly", width=10)
        self.quality.set(self.inputs.get("quality", "high"))
        self.quality.pack(side="left", padx=4)
        self.status = tk.StringVar(value="위 입력란에 캐릭터 설명이나 수정 요청을 입력하세요.")
        ttk.Label(panel, textvariable=self.status, wraplength=770).pack(anchor="w", pady=5)
        root.geometry("850x710")
        root.minsize(720, 500)
        if self.inputs.get("sheet"):
            self.show("sheet")
        elif self.inputs.get("concept"):
            self.show("concept")

    def save_prompt(self, _event=None):
        self.inputs["prompt"] = self.prompt.get()
        save(self.state, self.inputs)

    def close(self):
        if self.process:
            messagebox.showinfo("작업 중", "현재 단계가 끝난 뒤 창을 닫아 주세요.")
        else:
            self.root.destroy()

    def show(self, key):
        path = self.job/"preview.png" if key == "preview" else self.inputs.get(key)
        if not path or not Path(path).is_file():
            self.status.set("먼저 해당 이미지를 준비하세요.")
            return
        with Image.open(path) as image:
            image.thumbnail((810, 455))
            self.photo = ImageTk.PhotoImage(image)
        self.picture.configure(image=self.photo, text="")
        self.status.set(str(path))

    def accept(self, key, path):
        try:
            if key != "concept":
                views(path)
            self.inputs[key] = str(path)
            self.show(key)
        except (OSError, ValueError) as error:
            self.status.set(str(error))
            self.inputs = json.loads(self.state.read_text(encoding="utf8")) if self.state.exists() else {}
            return
        for dependent in {"concept": ("sheet", "head", "hands"), "sheet": ("head", "hands")}.get(key, ()):
            self.inputs.pop(dependent, None)
        save(self.state, self.inputs)

    def pick(self, key):
        path = filedialog.askopenfilename(filetypes=[("PNG", "*.png")])
        if path:
            self.accept(key, Path(path))

    def art(self, key, edit=False):
        source = "sheet" if key in ("head", "hands") else "concept"
        reference = self.inputs.get(source) if edit or key != "concept" else None
        if (edit or key != "concept") and not reference:
            self.status.set("먼저 원화나 4면도를 선택하세요.")
            return
        prompt = self.prompt.get().strip() if key == "concept" else ""
        self.save_prompt()
        if key == "concept" and not prompt:
            self.status.set("설명이나 수정 요청을 입력하세요.")
            return
        if reference:
            self.show(source)
        if not messagebox.askokcancel("이미지 생성 승인", "ChatGPT 로그인으로 생성합니다. Codex 사용 한도가 적용됩니다.\n입력한 설명 또는 선택한 참고 이미지를 전송할까요?"):
            return
        target = self.job / f"{key}-{time.time_ns()}.png"
        args = {"concept": ["concept", "--prompt", prompt], "sheet": ["turnaround", "--approve"]}.get(
            key, ["detail", "--part", key, "--approve"])
        if reference:
            args.extend(["--reference", reference])
        self.run([*args, "--provider", "codex", "--output", target], lambda: self.accept(key, target))

    def build(self):
        level = self.quality.get()
        if "sheet" not in self.inputs or (level == "ultra" and "hands" not in self.inputs):
            self.status.set("4면도가 필요합니다. ultra는 손 상세도도 먼저 준비하세요.")
            return
        missing = [self.inputs[k] for k in ("sheet", *STAGES[level])
                   if k in self.inputs and not Path(self.inputs[k]).is_file()]
        if missing:
            self.status.set(f"입력 파일을 다시 선택하세요 · {missing[0]}")
            return
        self.inputs["quality"] = level
        self.save_prompt()
        save(self.state, self.inputs)
        args = ["build", "--sheet", self.inputs["sheet"], "--quality", level, "--job", self.job,
                "--approve", "--rig"]
        for part in STAGES[level]:
            if part in self.inputs:
                args.extend(["--"+part+"-sheet", self.inputs[part]])
        self.run(args, lambda: self.show("preview"))

    def publish(self):
        if not (self.job/"model.glb").is_file():
            self.status.set("먼저 모델을 생성하세요.")
            return
        self.show("preview")
        project = self.project or filedialog.askdirectory()
        if project and messagebox.askokcancel("등록 승인", f"마지막으로 생성된 모델을 등록할까요?\n{project}"):
            self.run(["publish", "--job", self.job, "--project", project, "--assetcook",
                      self.assetcook, "--approve"], lambda: self.status.set("등록 완료 · " + str(project)))

    def run(self, args, success):
        log = self.job / "studio.log"
        with log.open("wb") as stream:
            self.process = subprocess.Popen([sys.executable, "-u", Path(__file__).with_name("pipeline.py"), *args],
                                            stdout=stream, stderr=subprocess.STDOUT,
                                            env={**os.environ, "PYTHONUTF8": "1"},
                                            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        for button in self.buttons:
            button.state(["disabled"])
        self.quality.state(["disabled"])

        def poll():
            rc = self.process.poll()
            if rc is None:
                tail = log.read_bytes().decode("utf8", "replace").strip().splitlines()
                self.status.set("처리 중 · " + (tail[-1][:115] if tail else args[0]))
                self.root.after(500, poll)
                return
            self.process = None
            for button in self.buttons:
                button.state(["!disabled"])
            self.quality.state(["!disabled"])
            if rc:
                lines = log.read_bytes().decode("utf8", "replace").strip().splitlines()
                self.status.set(f"{lines[-1][:95] if lines else '작업 실패'} · {log}")
            else:
                success()
        poll()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--job", required=True, type=Path)
    parser.add_argument("--project", type=Path)
    parser.add_argument("--assetcook", default="assetcook")
    parser.add_argument("--manual", action="store_true")
    args = parser.parse_args()
    window = tk.Tk()
    try:
        (ManualStudio if args.manual else Studio)(window, args.job, args.project, args.assetcook)
    except RuntimeError as error:
        window.withdraw()
        messagebox.showerror("캐릭터 생성", str(error))
        window.destroy()
        sys.exit(1)
    window.mainloop()
