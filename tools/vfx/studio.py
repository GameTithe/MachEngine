"""MachStudio's project-scoped AetherFX workbench."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from io import BytesIO
import os
from pathlib import Path
import re
import tkinter as tk
from tkinter import filedialog, font, messagebox, ttk

from PIL import Image, ImageOps, ImageTk

import author
import effect
from preview import Preview
from work_progress import Progress
from registry import Registry, TRIGGERS, parse, read, sha
from tuning import Tuning


def style(root):
    root.configure(background="#10141b")
    font.nametofont("TkDefaultFont").configure(family="Malgun Gothic", size=-13)
    font.nametofont("TkTextFont").configure(family="Malgun Gothic", size=-13)
    theme = ttk.Style(root)
    theme.theme_use("clam")
    bg, fg, field, line = "#151a23", "#eef3fb", "#212a38", "#344154"
    theme.configure(".", background=bg, foreground=fg, darkcolor=line, lightcolor=line, bordercolor=line,
                    fieldbackground=field, troughcolor="#10141b", arrowcolor=fg, focuscolor="#3c5674")
    theme.configure("TFrame", background=bg)
    theme.configure("Title.TLabel", font=("Malgun Gothic", -16, "bold"))
    theme.configure("Muted.TLabel", foreground="#acbace", font=("Malgun Gothic", -12))
    theme.configure("TButton", background="#293445", padding=(6, 5), borderwidth=0, width=-1)
    theme.map("TButton", background=[("active", "#38516c"), ("pressed", "#19344e")])
    theme.configure("Accent.TButton", foreground="#0a191f", background="#6cded9",
                    font=("Malgun Gothic", -13, "bold"), padding=(7, 7))
    theme.map("Accent.TButton", background=[("active", "#98eee9"), ("pressed", "#50beb8")])
    theme.configure("Toolbutton", foreground="#bbcae0", padding=(8, 5), borderwidth=0)
    theme.map("Toolbutton", background=[("selected", "#26424f"), ("active", field)],
              foreground=[("selected", "#72eee8")])
    theme.configure("Treeview", background=field, rowheight=25, borderwidth=0)
    theme.configure("Treeview.Heading", background="#1a212e", padding=(2, 4), relief="flat")
    theme.map("Treeview", background=[("selected", "#2b485c")])
    theme.map("Treeview.Heading", background=[("active", "#27394c")])
    theme.configure("TCheckbutton", indicatorbackground=field, indicatorforeground="#6cded9")
    theme.map("TCheckbutton", background=[("active", bg)])
    theme.configure("TCombobox", background=field, padding=(4, 4))
    theme.map("TCombobox", fieldbackground=[("readonly", field)], foreground=[("readonly", fg)])
    theme.configure("TEntry", padding=(4, 4), insertcolor=fg)
    theme.configure("TProgressbar", background="#6cded9", borderwidth=0)
    root.option_add("*TCombobox*Listbox.background", field)
    root.option_add("*TCombobox*Listbox.foreground", fg)


def buttons(parent, *items):
    row = ttk.Frame(parent)
    row.pack(fill="x", pady=4)
    for col, (text, action) in enumerate(items):
        row.columnconfigure(col, weight=1, uniform="button")
        ttk.Button(row, text=text, command=action).grid(row=0, column=col, sticky="ew", padx=2)


class Studio:
    def __init__(self, root, project, *, auto=True):
        self.root, self.reg = root, Registry(project)
        self.work = self.reg.work
        self.pool = ThreadPoolExecutor(max_workers=1)
        self.job = self.reference = self.key = None
        self.entries, self.expected = self.reg.snapshot()
        style(root)
        root.title(f"MachFX   /   {self.reg.project.name}   ·   AetherFX")
        root.minsize(1090, 675)
        root.geometry(f"{min(1310, root.winfo_screenwidth()-50)}x{min(830, root.winfo_screenheight()-82)}")
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.bind("<Destroy>", lambda e: self.pool.shutdown(wait=False) if e.widget == root else None)
        top = ttk.Frame(root, padding=(18, 10))
        top.pack(fill="x")
        ttk.Label(top, text="MachFX", foreground="#6cded9", font=("Segoe UI", -21, "bold")).pack(side="left")
        ttk.Label(top, text="   /   이펙트 작업창     ·     " + self.reg.project.name[:44]).pack(side="left")
        ttk.Button(top, text="작업 폴더", command=self.open_folder).pack(side="right")
        ttk.Label(top, text="AetherFX    ·    Windows   ", style="Muted.TLabel").pack(side="right")
        bottom = ttk.Frame(root, padding=(14, 7))
        bottom.pack(side="bottom", fill="x")
        self.status = tk.StringVar(value="참고 자료와 요청은 작업 폴더에 남고 승인한 효과만 프로젝트에 들어갑니다.")
        self.progress = Progress(bottom)
        self.progress.pack(side="right")
        ttk.Label(bottom, textvariable=self.status, width=1, anchor="w").pack(side="left", fill="x", expand=True)
        body = tk.Frame(root, background="#10141b")
        body.pack(fill="both", expand=True, padx=6, pady=6)
        body.rowconfigure(0, weight=1)
        body.columnconfigure(1, weight=1)
        for col, make in enumerate((self.creation, self.review, self.binding)):
            panel = ttk.Frame(body, padding=14, width=300 if col != 1 else 1)
            panel.grid(row=0, column=col, sticky="nsew", padx=3)
            panel.pack_propagate(False)
            make(panel)
        self.refresh()
        self.history()
        if self.revisions.get_children():
            self.select(self.revisions.get_children()[0])
        elif auto and effect.BINARY.is_file() and self.example.get():
            root.after(50, self.demo)

    def creation(self, parent):
        ttk.Label(parent, text="로컬 예제", style="Title.TLabel").pack(anchor="w", pady=(0, 7))
        options = effect.examples()
        self.example = ttk.Combobox(parent, state="readonly", values=options)
        self.example.pack(fill="x")
        if options:
            self.example.set("lightning_strike" if "lightning_strike" in options else options[0])
        buttons(parent, ("예제 렌더", self.demo), ("JSON 열기", self.import_file))
        ttk.Separator(parent).pack(fill="x", pady=10)
        ttk.Label(parent, text="Codex 연출   ·   이펙트 단독", style="Title.TLabel").pack(anchor="w")
        ttk.Label(parent, text="무기와 캐릭터를 제외하고 효과만 만듭니다.", style="Muted.TLabel").pack(anchor="w", pady=5)
        self.prompt = tk.Text(parent, height=5, wrap="word", undo=True, relief="flat",
                              font="TkTextFont", padx=9, pady=8, spacing2=3,
                              background="#212a38", foreground="white", insertbackground="#ffffff")
        self.prompt.pack(fill="x")
        buttons(parent, ("이미지 · 영상", self.pick), ("콘티 기록", self.boards), ("참고 해제", lambda: self.set_ref(None)))
        self.pic = tk.Label(parent, text="참고 자료  /  콘티", font="TkDefaultFont",
                            background="#191f2b", foreground="#abb8ca", height=1)
        self.pic.pack(fill="both", expand=True, pady=(3, 5))
        self.pic.bind("<Button-1>", self.enlarge)
        self.pic.bind("<Configure>", self.draw_reference)
        self.ref_name = ttk.Label(parent, text="60초 이하의 영상은 6컷으로 요약합니다.", style="Muted.TLabel", width=1)
        self.ref_name.pack(fill="x")
        ttk.Button(parent, text="ChatGPT로 4컷 콘티 만들기", command=lambda: self.ai(True)).pack(fill="x", pady=6)
        self.modify = tk.BooleanVar()
        ttk.Checkbutton(parent, text="선택한 시안을 바탕으로 수정", variable=self.modify).pack(anchor="w", pady=4)
        ttk.Button(parent, text="Codex로 시안 생성", style="Accent.TButton",
                   command=lambda: self.ai(False)).pack(fill="x", pady=5)
        ttk.Label(parent, text="콘티와 AI 시안 생성 시 선택한 입력을 ChatGPT에 전송하고 구독 한도를 사용합니다.",
                  style="Muted.TLabel", wraplength=270).pack(anchor="w")

    def boards(self):
        if self.job:
            return
        folder = self.work / "boards"
        if not folder.is_dir():
            self.status.set("이 프로젝트에 저장한 콘티가 없습니다.")
            return
        self.pick(folder)

    def review(self, parent):
        self.preview = Preview(parent, self.work, self.status.set)
        self.preview.pack(fill="both", expand=True)
        head = ttk.Frame(parent)
        head.pack(fill="x", pady=(4, 5))
        ttk.Label(head, text="시안 기록", style="Title.TLabel").pack(side="left")
        ttk.Button(head, text="새로고침", command=self.reload).pack(side="right")
        ttk.Button(head, text="입력 복원", command=self.restore).pack(side="right", padx=4)
        frame = ttk.Frame(parent)
        frame.pack(fill="x")
        scroll = ttk.Scrollbar(frame)
        scroll.pack(side="right", fill="y")
        self.revisions = ttk.Treeview(frame, columns=("date", "name", "length"), height=3,
                                      show="headings", selectmode="browse", yscrollcommand=scroll.set)
        self.revisions.pack(fill="x")
        scroll.configure(command=self.revisions.yview)
        for key, title, width in [("date", "만든 시각", 138), ("name", "시안", 150), ("length", "재생 시간", 83)]:
            self.revisions.heading(key, text=title)
            self.revisions.column(key, width=width, stretch=key == "name")
        self.revisions.bind("<<TreeviewSelect>>", self.chosen)
        bar = ttk.Frame(parent)
        bar.pack(fill="x", pady=(8, 0))
        ttk.Label(bar, text="등록 목록").pack(side="left")
        self.assets = ttk.Combobox(bar, state="readonly", width=7)
        self.assets.pack(side="left", fill="x", expand=True, padx=5)
        for text, action in [("불러오기", self.load_asset), ("켜기·끄기", lambda: self.manage(False)),
                             ("연결 해제", lambda: self.manage(True))]:
            ttk.Button(bar, text=text, command=action).pack(side="left", padx=1)

    def binding(self, parent):
        self.tuning = Tuning(parent, self.revise)
        self.tuning.pack(fill="both", expand=True)
        ttk.Separator(parent).pack(fill="x", pady=10)
        ttk.Label(parent, text="게임에 연결", style="Title.TLabel").pack(anchor="w")
        self.id = tk.StringVar()
        self.trigger = ttk.Combobox(parent, state="readonly", values=list(TRIGGERS.values()))
        self.trigger.current(0)
        self.trigger.bind("<<ComboboxSelected>>", self.trigger_change)
        self.offset = [tk.StringVar(value="0") for _ in range(3)]
        self.scale = tk.StringVar(value="1")
        self.loop = tk.BooleanVar()
        row = ttk.Frame(parent)
        row.pack(fill="x", pady=5)
        ttk.Label(row, text="ID", width=4).pack(side="left")
        ttk.Entry(row, textvariable=self.id).pack(side="left", expand=True, fill="x")
        self.trigger.pack(fill="x")
        row = ttk.Frame(parent)
        row.pack(fill="x", pady=5)
        for col, (var, label) in enumerate(zip([*self.offset, self.scale], ["X", "Y", "Z 높이", "크기"])):
            row.columnconfigure(col, weight=1)
            ttk.Label(row, text=label, style="Muted.TLabel").grid(row=0, column=col)
            ttk.Entry(row, width=5, textvariable=var).grid(row=1, column=col, sticky="ew", padx=2)
        self.repeat = ttk.Checkbutton(parent, text="시작 시 반복   ·   위치 단위 m", variable=self.loop)
        self.repeat.pack(anchor="w", pady=(0, 5))
        ttk.Button(parent, text="시안 승인 및 등록", style="Accent.TButton", command=self.publish).pack(fill="x")

    def start(self, text, fn, done):
        if self.job:
            return
        self.status.set("작업 중에는 새 요청을 시작할 수 없습니다.")
        report = self.progress.begin(text)
        self.job = self.pool.submit(fn, report)
        self.root.after(80, self.poll, done)

    def poll(self, done):
        if not self.job.done():
            self.progress.refresh()
            self.root.after(80, self.poll, done)
            return
        finished, self.job = self.job, None
        try:
            result = finished.result()
            self.progress.refresh()
            self.progress.finish(True)
            done(result)
        except Exception as error:
            self.progress.finish(False)
            self.error(error)

    def error(self, error):
        self.status.set(f"처리 중단   ·   {str(error)[:120]}")
        messagebox.showerror("MachFX", str(error)[:600], parent=self.root)

    def open_folder(self):
        folder = self.work / self.key if self.key else self.work
        folder.mkdir(parents=True, exist_ok=True)
        os.startfile(folder)

    def demo(self):
        name = self.example.get()
        self.start(f"{name}   ·   예제 렌더 중",
                   lambda report: effect.draft(self.work, effect.example(name), progress=report), self.created)

    def import_file(self):
        if not self.job:
            path = filedialog.askopenfilename(filetypes=[("AetherFX JSON", "*.json")])
            if path:
                self.start("효과 검증 및 렌더 중",
                           lambda report: effect.draft(self.work, read(Path(path)), progress=report), self.created)

    def pick(self, folder=None):
        if not self.job:
            path = filedialog.askopenfilename(parent=self.root, initialdir=folder, filetypes=[
                ("저장한 콘티", "*.png") if folder else
                ("이미지 및 영상", "*.png *.jpg *.jpeg *.webp *.gif *.mp4 *.mov *.webm")])
            if path:
                self.start("참고 자료 확인 중", lambda _: author.prepare(path),
                           lambda data: self.set_ref(data, Path(path).name))

    def set_ref(self, data, name=""):
        self.reference = data
        if data:
            with Image.open(BytesIO(data)) as image:
                self.ref_source = ImageOps.contain(image, (258, 180))
            self.draw_reference()
        else:
            self.pic.configure(image="", text="참고 자료  /  콘티", height=1, cursor="arrow")
        self.ref_name.configure(text=name + "   ·   클릭해 확대" if data else "60초 이하의 영상은 6컷으로 요약합니다.")
        if name == "4컷 콘티" and data:
            self.status.set("콘티 완성   ·   왼쪽 이미지를 눌러 확대하거나 콘티 기록에서 다시 열 수 있습니다.")
        else:
            self.status.set("참고 자료가 적용되었습니다." if data else "참고 자료를 해제했습니다.")

    def draw_reference(self, event=None):
        if self.reference:
            height = max(8, self.pic.winfo_height() - 4)
            self.ref_img = ImageTk.PhotoImage(ImageOps.contain(self.ref_source, (258, height)))
            self.pic.configure(image=self.ref_img, height=1, cursor="hand2")

    def enlarge(self, event=None):
        if self.reference:
            window = tk.Toplevel(self.root)
            window.title("참고 자료")
            with Image.open(BytesIO(self.reference)) as image:
                image.thumbnail((self.root.winfo_screenwidth() - 90, self.root.winfo_screenheight() - 150))
                window.photo = ImageTk.PhotoImage(image)
            tk.Label(window, image=window.photo, background="#191f2b").pack()

    def ai(self, board):
        if self.job:
            return
        direction = self.prompt.get("1.0", "end").strip()
        ref = self.reference
        if not direction and not ref:
            self.status.set("연출 설명이나 참고 자료를 먼저 추가하세요.")
            self.prompt.focus_set()
            return
        if not board and self.tuning.locked():
            self.modify.set(True)
        modifying = self.modify.get() and not board
        key = self.key if modifying else None
        if modifying and not self.reviewed():
            return
        source = self.tuning.data if key else None
        locked = self.tuning.locked() if key else ()
        inputs = ["연출 설명"] if direction else []
        if ref:
            inputs.append("참고 이미지 또는 영상 요약 컷")
        if source:
            inputs.append("시안 JSON 및 렌더 결과")
        title = "ChatGPT 콘티" if board else "Codex · AetherFX"
        if not messagebox.askokcancel(title, ", ".join(inputs) + "을 ChatGPT로 전송합니다.\n"
                                      "구독 한도를 사용해 생성할까요?", parent=self.root):
            return
        if board:
            def storyboard(report):
                path = author.concept(self.work, direction, ref, progress=report)
                return author.prepare(path)

            self.start("4컷 콘티 준비 중", storyboard, lambda data: self.set_ref(data, "4컷 콘티"))
        else:
            self.start("Codex 시안 준비 중",
                       lambda report: author.generate(self.work, direction, ref, source, parent=key,
                                                      locked=locked, progress=report),
                       self.created)

    def revise(self):
        if self.job or not self.key:
            return
        key, locks = self.key, self.tuning.locked()
        try:
            data = self.tuning.changes()
        except ValueError as error:
            self.error(error)
            return
        self.start("레이어와 컨트롤 변경 검수 중", lambda report: effect.draft(
            self.work, data, parent=key, locked=locks, progress=report), self.created)

    def reviewed(self):
        if not self.key:
            self.status.set("먼저 제작하거나 편집할 시안을 선택하세요.")
            return False
        try:
            if self.tuning.changes() == self.tuning.data:
                return True
            self.status.set("검수되지 않은 수정이 있습니다. 수정본 렌더 후 다시 시도하세요.")
        except ValueError as error:
            self.error(error)
        return False

    def created(self, info):
        self.history()
        self.select(info["revision"], inherit=bool(self.key and self.key == info["parent"]))

    def history(self):
        self.revisions.delete(*self.revisions.get_children())
        for folder in sorted(self.work.glob("*"), reverse=True):
            if not effect.REVISION.fullmatch(folder.name):
                continue
            try:
                info = parse(read(folder / "review.json"))
                dt = datetime.strptime(folder.name[:15], "%Y%m%d-%H%M%S").replace(tzinfo=timezone.utc)
                label = dt.astimezone().strftime("%m/%d %H:%M:%S")
                name = ("↳  " if info.get("parent") else "") + info["name"]
                self.revisions.insert("", "end", iid=folder.name,
                                      values=(label, name, f'{info["wall_duration"]:.2f} s'))
            except (OSError, ValueError, KeyError, TypeError):
                continue
        if self.key and self.revisions.exists(self.key):
            self.revisions.selection_set(self.key)

    def chosen(self, event=None):
        selection = self.revisions.selection()
        if selection and selection[0] != self.key:
            self.select(selection[0])

    def select(self, key, inherit=False):
        try:
            info, data = effect.revision(self.work, key)
            self.tuning.reset(data, info["locked"])
            self.preview.reset(info)
            self.key = key
            self.revisions.selection_set(key)
            self.revisions.see(key)
            if not inherit:
                self.id.set(re.sub("[^A-Za-z0-9_-]+", "_", info["name"].lower()).strip("_")[:64] or "effect")
            msg = "시안 검수   ·   타임라인에서 확인한 뒤 게임에 연결하세요."
            if any(n.get("type") == "volume" for n in self.tuning.doc["nodes"]):
                msg = "이 효과에 포함된 볼륨은 마하 DX12에서 표시되지 않습니다."
            self.status.set(msg)
        except (OSError, ValueError, KeyError, TypeError) as error:
            if not self.job:
                self.progress.finish(False)
            self.error(error)

    def restore(self):
        if not self.key or self.job:
            return
        info = self.preview.info
        self.prompt.delete("1.0", "end")
        self.prompt.insert("1.0", info.get("notes", ""))
        path = self.work / self.key / "reference.png"
        self.set_ref(author.prepare(path) if path.is_file() else None, "이전 참고 자료")
        self.modify.set(True)
        self.status.set("선택한 시안의 요청을 복원했습니다. 새로 만들 내용만 입력하세요.")

    def trigger_change(self, event=None):
        startup = self.trigger.current() == 0
        if not startup:
            self.loop.set(False)
        self.repeat.state(["!disabled" if startup else "disabled"])

    def refresh(self, name=None):
        try:
            self.entries, self.expected = self.reg.snapshot()
            self.assets["values"] = [("사용" if item["enabled"] else "중지") + "   ·   " + item["id"]
                                     for item in self.entries]
            if self.entries:
                index = next((i for i, item in enumerate(self.entries) if item["id"] == name), 0)
                self.assets.current(index)
            else:
                self.assets.set("등록된 효과 없음")
        except (OSError, ValueError) as error:
            self.error(error)

    def reload(self):
        self.refresh()
        self.history()

    def load_asset(self):
        if self.assets.current() < 0 or self.job:
            return
        item = self.entries[self.assets.current()]

        def ready(info):
            self.created(info)
            self.id.set(item["id"])
            self.trigger.set(TRIGGERS[item["trigger"]])
            self.trigger_change()
            self.scale.set(str(item["scale"]))
            self.loop.set(item["loop"])
            for field, value in zip(self.offset, item["offset"]):
                field.set(str(value))
        self.start("등록된 원본 검수 중", lambda report: effect.draft(
            self.work, self.reg.effect(item), progress=report), ready)

    def publish(self):
        if self.job or not self.reviewed():
            return
        name = self.id.get().strip()
        replacing = any(x["id"] == name for x in self.entries)
        try:
            trigger = tuple(TRIGGERS)[self.trigger.current()]
            data = self.tuning.data
            if sha(data) != self.preview.info["sha256"]:
                raise ValueError("현재 미리보기와 원본이 다릅니다. 시안을 다시 선택하세요.")
            verb = "교체" if replacing else "등록"
            if messagebox.askokcancel("게임 이펙트 " + verb,
                    f"{name}  /  {TRIGGERS[trigger]}\n이 효과를 {verb}하고 사용할까요?", parent=self.root):
                self.reg.update(self.expected, name, data=data, trigger=trigger,
                                offset=[float(x.get()) for x in self.offset], scale=float(self.scale.get()),
                                loop=self.loop.get())
                self.refresh(name)
                self.status.set(f"{name} {verb} 완료   ·   MachStudio에서 목록을 새로고침하고 게임을 다시 실행하세요.")
        except (OSError, ValueError, RuntimeError) as error:
            self.error(error)

    def manage(self, remove):
        if self.assets.current() < 0 or self.job:
            return
        item = self.entries[self.assets.current()]
        name, enabled = item["id"], not item["enabled"]
        verb = "연결 해제" if remove else ("사용" if enabled else "중지")
        if messagebox.askokcancel("등록 목록", f"{name} 효과를 {verb}할까요?", parent=self.root):
            try:
                self.reg.update(self.expected, name, enabled=None if remove else enabled)
                self.refresh(name)
                self.status.set(f"{name} {verb} 완료   ·   게임을 다시 실행하면 적용됩니다.")
            except (OSError, ValueError, RuntimeError) as error:
                self.error(error)

    def close(self):
        if self.job:
            self.status.set("현재 작업을 마친 후 닫을 수 있습니다.")
        else:
            self.root.destroy()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--project", required=True, type=Path)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    root = tk.Tk()
    root.withdraw()
    try:
        studio = Studio(root, args.project, auto=not args.smoke)
    except Exception as error:
        if not args.smoke:
            messagebox.showerror("MachFX", str(error), parent=root)
        raise
    if args.smoke:
        root.update_idletasks()
        root.destroy()
    else:
        root.deiconify()
        root.mainloop()
