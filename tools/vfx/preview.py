"""Tk preview player. Only a captured revision can be scrubbed or registered."""
import time
import tkinter as tk
from tkinter import ttk

from PIL import Image, ImageOps, ImageTk


class Preview(ttk.Frame):
    def __init__(self, parent, work, report):
        super().__init__(parent)
        self.work, self.report = work, report
        self.info = self.pinned = self.timer = self.paint_timer = None
        self.index = 0
        self.mode = tk.StringVar(value="재생")
        self.title = ttk.Label(self, text="렌더 미리보기", style="Title.TLabel", anchor="w", width=1)
        self.title.pack(fill="x", pady=(0, 7))
        bar = ttk.Frame(self)
        bar.pack(fill="x", pady=(0, 8))
        for label in ("재생", "시간별 컷", "6방향", "비교"):
            ttk.Radiobutton(bar, text=label, value=label, variable=self.mode, style="Toolbutton",
                            command=self.change_mode).pack(side="left", padx=(0, 4))
        ttk.Button(bar, text="비교 기준 지정", command=self.pin).pack(side="right")
        self.stage = tk.Canvas(self, width=1, height=1, background="#191f2b", highlightthickness=0)
        self.stage.pack(fill="both", expand=True)
        self.stage.bind("<Configure>", self.defer)
        self.stage.bind("<Button-1>", lambda e: self.toggle())
        self.position = tk.DoubleVar()
        self.seek = ttk.Scale(self, variable=self.position, from_=0, to=1, command=self.scrub)
        self.seek.pack(fill="x", pady=(6, 0))
        transport = ttk.Frame(self)
        transport.pack(fill="x")
        self.play = ttk.Button(transport, text="재생", command=self.toggle)
        self.play.pack(side="left")
        for delta, label in [(-1, "◀"), (1, "▶")]:
            ttk.Button(transport, text=label, width=2, command=lambda i=delta: self.step(i)).pack(side="left", padx=2)
        self.rate = ttk.Combobox(transport, state="readonly", values=("0.25×", "0.5×", "1×", "2×"), width=5)
        self.rate.current(2)
        self.rate.pack(side="left", padx=4)
        self.rate.bind("<<ComboboxSelected>>", lambda e: self.pause())
        self.clock = ttk.Label(transport, text="0.00 s", style="Muted.TLabel")
        self.clock.pack(side="right")
        self.stats = ttk.Label(self, style="Muted.TLabel", text="검수할 시안을 만드세요.", width=1)
        self.stats.pack(fill="x", pady=6)

    def reset(self, info):
        self.pause()
        self.info = info
        self.mode.set("재생")
        self.title.configure(text=info["name"])
        self.seek.configure(to=max(1, info["count"] - 1))
        self.stats.configure(text=(f'{info["fps"]:.1f} fps    ·    밝기 정점의 화면 점유율 {info["coverage"]:.1%}'
                                   f'    ·    최대 오버드로 {info["render"]["overdraw"]:.2f}×'))
        self.select(info["peak"])

    def pin(self):
        if self.info:
            self.pinned = self.info
            self.report(f'{self.info["name"]} 시안을 고정했습니다. 다른 시안을 불러온 뒤 비교를 선택하세요.')

    def change_mode(self):
        if self.mode.get() == "비교" and not self.pinned:
            self.mode.set("재생")
            self.report("비교할 시안을 선택하고 비교 기준을 먼저 지정하세요.")
        self.pause()
        self.paint()

    def defer(self, event=None):
        if self.paint_timer:
            self.after_cancel(self.paint_timer)
        self.paint_timer = self.after(65, self.paint)

    def pause(self):
        if self.timer:
            self.after_cancel(self.timer)
            self.timer = None
        self.play.configure(text="재생")

    def toggle(self):
        if not self.info:
            return
        if self.timer:
            self.pause()
            return
        self.motion_view()
        self.play.configure(text="정지")
        self.start = time.monotonic()
        self.first = self.index
        self.tick()

    def tick(self):
        fps = self.info["fps"] * float(self.rate.get()[:-1])
        frame = (self.first + int((time.monotonic() - self.start) * fps)) % self.info["count"]
        if frame != self.index:
            self.select(frame)
        self.timer = self.after(min(80, max(8, int(500 / fps))), self.tick)

    def motion_view(self):
        if self.mode.get() != "비교":
            self.mode.set("재생")

    def select(self, i):
        self.index = min(i, self.info["count"] - 1)
        self.position.set(self.index)
        self.paint()

    def scrub(self, value):
        if self.info:
            self.pause()
            self.motion_view()
            self.select(round(float(value)))

    def step(self, delta):
        if self.info:
            self.pause()
            self.motion_view()
            self.select((self.index + delta) % self.info["count"])

    def paint(self):
        self.stage.delete("all")
        w, h = self.stage.winfo_width(), self.stage.winfo_height()
        if min(w, h) < 20:
            return
        if not self.info:
            self.stage.create_text(w // 2, h // 2, text="예제나 JSON 파일을 렌더하거나 Codex로 시안을 만드세요.",
                                   fill="#abb8ca", font="TkDefaultFont")
            return
        info = self.info
        frame_time = self.index / info["fps"]
        self.clock.configure(text=f'{frame_time:.2f} / {info["wall_duration"]:.2f} s   ·   {self.index+1}/{info["count"]}')
        key = self.mode.get()
        sources = [self.pinned, info] if key == "비교" else [info]
        self.images = []
        width = w // len(sources)
        for col, item in enumerate(sources):
            x = col * width + width // 2
            frame = min(round(frame_time * item["fps"]), item["count"] - 1)
            target = {"시간별 컷": "preview/contact_sheet.png", "6방향": "angles/contact_sheet.png"}.get(
                key, f"preview/frame_{frame:04d}.png")
            if len(sources) == 2:
                label = ("기준" if col == 0 else "선택") + "  ·  " + item["name"][:22]
                self.stage.create_text(x, 14, text=label, fill="#afbed2", font="TkDefaultFont")
            size = (max(1, width - 4), max(1, h - (58 if len(sources) == 2 else 4)))
            try:
                with Image.open(self.work / item["revision"] / target, formats=["PNG"]) as img:
                    scaled = ImageOps.contain(img, size, method=Image.Resampling.BILINEAR)
                photo = ImageTk.PhotoImage(scaled)
                self.images.append(photo)
                self.stage.create_image(x, h // 2, image=photo)
            except OSError:
                self.pause()
                self.stage.create_text(x, h // 2, text="시안을 다시 렌더하세요.", fill="#efb1ad")
