"""Single and bulk model jobs share one sequential, persistent queue."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from PIL import Image, ImageTk
from batch import Queue, commands
from categories import CATEGORIES


def category_label(item):
    key = item.get("category", "character")
    return CATEGORIES[key].label if key in CATEGORIES else key


def lock_job(directory):
    directory.mkdir(parents=True, exist_ok=True)
    handle = (directory / "queue.lock").open("a+b")
    try:
        if os.name == "nt":
            import msvcrt
            handle.seek(0)
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        handle.close()
        raise RuntimeError("이 프로젝트의 모델 생성 창이 이미 열려 있습니다.") from None
    return handle


class Studio:
    def __init__(self, root, job, project=None, assetcook="assetcook"):
        self.root, self.job = root, Path(job).resolve()
        self.project, self.assetcook = project, assetcook
        self.lock = lock_job(self.job)
        root.bind("<Destroy>", lambda event: self.lock.close() if event.widget == root else None)
        self.queue = Queue(self.job)
        self.active = self.process = None
        self.todo = []
        self.image = ""
        self.status = tk.StringVar(value="프롬프트와 이미지 중 하나 이상을 입력하세요.")
        self.count = tk.StringVar(value="1")
        root.title("Mach · 3D 모델 생성 · 개별 / 벌크   /   " + self.job.name)
        root.protocol("WM_DELETE_WINDOW", self.close)
        frame = ttk.Frame(root, padding=18)
        frame.pack(fill="both", expand=True)
        top = ttk.Frame(frame)
        top.pack(fill="x")
        ttk.Label(top, text="3D 모델 생성", font=("Malgun Gothic", 16, "bold")).pack(side="left")
        self.mode = tk.StringVar(value="single")
        for key, label in [("bulk", "벌크"), ("single", "개별")]:
            ttk.Radiobutton(top, text=label, value=key, variable=self.mode,
                            command=self.layout).pack(side="right", padx=8)
        options = ttk.Frame(frame)
        options.pack(fill="x", pady=(12, 0))
        ttk.Label(options, text="카테고리").pack(side="left")
        self.category = ttk.Combobox(options, state="readonly", width=14,
                                     values=[c.label for c in CATEGORIES.values()])
        self.category.current(tuple(CATEGORIES).index("character"))
        self.category.pack(side="left", padx=10)
        self.category_hint = ttk.Label(options, text=CATEGORIES["character"].hint,
                                       foreground="#526170", wraplength=430)
        self.category_hint.pack(side="left")
        self.category.bind("<<ComboboxSelected>>", self.choose_category)
        entry = ttk.Frame(frame)
        entry.pack(fill="x", pady=10)
        right = ttk.Frame(entry)
        right.pack(side="right", padx=(12, 0))
        self.pick_button = ttk.Button(right, text="＋  이미지 선택", width=20, compound="top", command=self.pick)
        self.pick_button.pack(fill="x")
        self.clear = ttk.Button(right, text="이미지 제거", command=lambda: self.set_image(""))
        ttk.Label(entry, text="프롬프트").pack(anchor="w")
        self.prompt = tk.Text(entry, height=5, wrap="word", font=("Malgun Gothic", 11),
                              relief="solid", bd=1, padx=8, pady=6, undo=True)
        self.prompt.pack(fill="x", expand=True)
        actions = ttk.Frame(frame)
        actions.pack(fill="x")
        ttk.Label(actions, text="시도 횟수").pack(side="left")
        ttk.Spinbox(actions, from_=1, to=99, width=5, textvariable=self.count).pack(side="left", padx=8)
        self.start = ttk.Button(actions, command=self.start_jobs)
        self.start.pack(side="right")
        self.add = ttk.Button(actions, text="＋  큐에 추가", command=self.enqueue)
        self.pause = ttk.Button(actions, text="이번 시도 후 멈춤", command=self.pause_jobs)
        notice = "생성 시 입력을 ChatGPT로 전송합니다. 시도마다 Codex 사용 한도가 적용됩니다."
        if project:
            notice += " 완성된 모델은 프로젝트에 등록됩니다."
        ttk.Label(frame, text=notice, foreground="#526170", wraplength=665).pack(anchor="w", pady=8)
        ttk.Label(frame, textvariable=self.status, wraplength=660).pack(side="bottom", anchor="w", pady=5)
        self.results = ttk.Frame(frame)
        self.preview = tk.Label(self.results, bg="#202630", fg="white", text="생성 결과")
        left = ttk.Frame(self.results, width=505)
        left.pack(side="left", fill="y", padx=(0, 10))
        left.pack_propagate(False)
        self.preview.pack(side="right", fill="both", expand=True)
        bar = ttk.Frame(left)
        bar.pack(side="bottom", fill="x", pady=5)
        for label, fn in [("대기 삭제", self.remove), ("실패 재시도", self.retry), ("결과 폴더", self.open_folder)]:
            ttk.Button(bar, text=label, command=fn).pack(side="left", padx=2)
        scroll = ttk.Scrollbar(left)
        scroll.pack(side="right", fill="y")
        self.tree = ttk.Treeview(left, columns=("category", "input", "attempt", "state"), show="headings",
                                 selectmode="browse", yscrollcommand=scroll.set)
        scroll.config(command=self.tree.yview)
        for key, name, width in [("category", "카테고리", 118), ("input", "입력", 169),
                                 ("attempt", "시도", 65), ("state", "상태", 120)]:
            self.tree.heading(key, text=name)
            self.tree.column(key, width=width)
        self.tree.pack(fill="both", expand=True)
        self.tree.bind("<<TreeviewSelect>>", self.inspect)
        for item in self.queue.items:
            self.render(item)
        self.restored = False
        if self.queue.items:
            self.mode.set("bulk")
            self.select(self.queue.items[-1])
        elif (self.job / "design.json").exists():
            old = json.loads((self.job / "design.json").read_text(encoding="utf8"))
            if old.get("concept") and Path(old["concept"]).is_file():
                self.set_image(old["concept"], restored=True)
            else:
                self.prompt.insert("1.0", old.get("prompt", ""))
        self.has_results = None
        self.root.update_idletasks()
        self.form_height = max(390, self.root.winfo_reqheight() + 20)
        self.layout()

    def category_key(self):
        return tuple(CATEGORIES)[self.category.current()]

    def choose_category(self, event=None):
        key = self.category_key()
        self.category_hint.configure(text=CATEGORIES[key].hint)
        # Legacy designs were always characters. Do not silently send one with a prop.
        if key != "character" and self.restored:
            self.set_image("")
            self.status.set("이전 캐릭터 원화를 해제했어요. 참고할 이미지가 있으면 선택하세요.")

    def layout(self):
        bulk = self.mode.get() == "bulk"
        self.start.configure(text="대기 큐 실행" if bulk else "생성 시작",
                             state="disabled" if self.active else "normal")
        self.add.pack_forget()
        self.pause.pack_forget()
        if bulk:
            self.add.pack(side="right", padx=6)
        if self.active:
            self.pause.pack(side="right")
        show_results = bulk or bool(self.queue.items)
        if show_results == self.has_results:
            return
        self.has_results = show_results
        if show_results:
            self.results.pack(fill="both", expand=True, pady=6)
        else:
            self.results.pack_forget()
        minimum = self.form_height + (190 if show_results else 0)
        self.root.minsize(760, minimum)
        self.root.geometry(f"880x{max(minimum, 700 if show_results else 405)}")

    def pick(self):
        path = filedialog.askopenfilename(filetypes=[("이미지", "*.png *.jpg *.jpeg *.webp")])
        if path:
            self.set_image(path)

    def set_image(self, path, restored=False):
        if path:
            try:
                with Image.open(path) as source:
                    source.thumbnail((145, 74))
                    self.thumb = ImageTk.PhotoImage(source)
            except (OSError, ValueError) as error:
                self.status.set(str(error))
                return
            label = "이전 원화 사용 중" if restored else "참고 이미지 변경"
            self.pick_button.configure(image=self.thumb, text=label)
            self.clear.pack(fill="x")
        else:
            self.pick_button.configure(image="", text="＋  이미지 선택")
            self.clear.pack_forget()
        self.image = path
        self.restored = restored

    def enqueue(self):
        try:
            added = self.queue.add(self.prompt.get("1.0", "end").strip(), self.image,
                                   int(self.count.get()), category=self.category_key())
        except (OSError, ValueError) as error:
            self.status.set("프롬프트 또는 이미지와 1~99 사이 횟수를 확인하세요. " + str(error))
            return []
        for item in added:
            self.render(item)
        if not self.active:
            self.select(added[0])
        if self.mode.get() == "bulk":
            self.prompt.delete("1.0", "end")
            self.set_image("")
            self.count.set("1")
        self.layout()
        return added

    def render(self, item):
        label = item["prompt"] or item.get("name") or Path(item["image"]).name
        state = {"pending": "대기", "running": item["stage"], "failed": "실패", "done": "완료"}
        values = (category_label(item), " ".join(label.split()), f"{item['attempt']}/{item['count']}",
                  state[item["status"]])
        if self.tree.exists(item["id"]):
            self.tree.item(item["id"], values=values)
        else:
            self.tree.insert("", "end", iid=item["id"], values=values)

    def select(self, item):
        self.tree.selection_set(item["id"])
        self.tree.see(item["id"])

    def selected(self):
        ids = self.tree.selection()
        return next((item for item in self.queue.items if item["id"] in ids), None)

    def inspect(self, event=None):
        item = self.selected()
        if not item:
            self.preview.configure(image="", text="생성 결과")
            return
        folder = self.queue.folder(item)
        label = item["prompt"] or item.get("name") or Path(item["image"]).name
        detail = item["error"] or f"{item['stage']} · {label[:105]}"
        self.status.set(f"{category_label(item)} · {detail}")
        for path in [folder/"preview.png", folder/"concept.png", Path(item["image"] or ".")]:
            if path.is_file():
                try:
                    with Image.open(path) as pic:
                        pic.thumbnail((min(320, max(150, self.root.winfo_width()-560)), 235))
                        self.photo = ImageTk.PhotoImage(pic)
                    self.preview.configure(image=self.photo)
                    return
                except OSError:
                    continue
        self.preview.configure(image="", text="생성 결과")

    def remove(self):
        item = self.selected()
        if item and item["status"] == "pending":
            self.queue.remove(item)
            self.tree.delete(item["id"])
            self.layout()

    def retry(self):
        item = self.selected()
        if item and item["status"] == "failed":
            self.queue.retry(item)
            self.render(item)
            self.mode.set("bulk")
            self.layout()
            self.status.set("대기 큐 실행을 누르면 이어서 생성합니다.")

    def open_folder(self):
        item = self.selected()
        if item:
            folder = self.queue.folder(item)
            if os.name == "nt":
                os.startfile(folder)
            else:
                subprocess.Popen(["open" if sys.platform == "darwin" else "xdg-open", folder])

    def start_jobs(self):
        if self.active:
            return
        if self.mode.get() == "single":
            entries = self.enqueue()
        else:
            entries = [i for i in self.queue.items if i["status"] == "pending"]
            if not entries:
                self.status.set("먼저 입력을 큐에 추가하세요.")
        self.todo = [i["id"] for i in entries]
        self.advance()

    def pause_jobs(self):
        self.todo.clear()
        self.status.set("현재 시도를 마친 뒤 멈춥니다.")

    def advance(self):
        follow = not self.active or self.selected() in (None, self.active)
        self.active = None
        while self.todo:
            key = self.todo.pop(0)
            item = next((i for i in self.queue.items if i["id"] == key and i["status"] == "pending"), None)
            if item:
                self.active = item
                self.steps = commands(item, self.queue.folder(item), self.project, self.assetcook)
                if follow:
                    self.select(item)
                self.layout()
                self.next_step()
                return
        self.layout()

    def change(self, **fields):
        self.queue.update(self.active, **fields)
        self.render(self.active)
        if self.selected() == self.active:
            self.inspect()

    def next_step(self):
        try:
            step = next(self.steps, None)
            if not step:
                (self.job / "studio.log").write_text("완료", encoding="utf8")
                self.change(status="done", stage="완료")
                self.root.after(1, self.advance)
                return
            stage, args = step
            self.change(status="running", stage=stage)
            (self.job / "studio.log").write_text(stage, encoding="utf8")
            self.log = self.queue.folder(self.active) / "studio.log"
            self.log_start = self.log.stat().st_size if self.log.exists() else 0
            with self.log.open("ab") as stream:
                self.process = subprocess.Popen(
                    [sys.executable, "-u", Path(__file__).with_name("pipeline.py"), *args],
                    stdout=stream, stderr=subprocess.STDOUT,
                    env={**os.environ, "PYTHONUTF8": "1"},
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        except (OSError, RuntimeError, ValueError) as error:
            self.fail(str(error))
            return
        self.root.after(400, self.poll)

    def poll(self):
        rc = self.process.poll()
        if rc is None:
            if self.active["stage"] == "3D 생성" and self.selected() == self.active:
                with self.log.open("rb") as stream:
                    stream.seek(max(self.log_start, self.log.stat().st_size - 1024))
                    lines = stream.read().decode("utf8", "replace").strip().splitlines()
                if lines and "기다리는 중" in lines[-1]:
                    self.status.set(f"{category_label(self.active)} · {lines[-1]}")
                elif lines:
                    self.status.set(f"{category_label(self.active)} · 3D 생성 · {lines[-1][:95]}")
            self.root.after(400, self.poll)
            return
        self.process = None
        if rc:
            with self.log.open("rb") as stream:
                stream.seek(max(0, self.log.stat().st_size - 2048))
                lines = stream.read().decode("utf8", "replace").strip().splitlines()
            self.fail(lines[-1][:150] if lines else f"종료 코드 {rc}")
        else:
            self.next_step()

    def fail(self, message):
        self.change(status="failed", error=self.active["stage"] + " · " + message)
        (self.job / "studio.log").write_text(self.active["error"], encoding="utf8")
        self.root.after(1, self.advance)

    def close(self):
        if self.active:
            self.pause_jobs()
            messagebox.showinfo("생성 중", "이번 시도 종료 후 창을 닫을 수 있습니다.")
        else:
            self.root.destroy()
