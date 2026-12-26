"""Worker threads publish plain data. Only the Tk event loop updates widgets."""
from queue import Empty, SimpleQueue
from time import monotonic
from tkinter import ttk

from author_tools import TOOLS


def activity_label(tool):
    if tool not in TOOLS:
        return ""
    if tool.startswith("render_"):
        return "미리보기 렌더"
    if tool.startswith("inspect_") or tool in ("simulate", "evaluate_effect"):
        return "시뮬레이션 및 검수"
    if tool == "save_effect":
        return "시안 저장"
    if tool in ("describe_vocabulary", "load_effect", "list_effects"):
        return "제작 준비"
    return "그래프 편집"


class Progress(ttk.Frame):
    def __init__(self, parent):
        super().__init__(parent)
        self.label = ttk.Label(self, foreground="#6cded9", anchor="e")
        self.label.pack(side="left", padx=10)
        self.bar = ttk.Progressbar(self, length=245)
        self.bar.pack(side="right")
        self.started = None

    def begin(self, text):
        events = self.events = SimpleQueue()
        self.started = monotonic()
        self.activity = None
        self.stage = text
        self.count = ""
        self.bar.configure(mode="indeterminate", value=0, maximum=100)
        self.bar.start(25)
        self.refresh()

        def report(stage, completed=None, total=None, *, activity=None):
            events.put((stage, completed, total, activity))

        return report

    def elapsed(self):
        minutes, seconds = divmod(int(monotonic() - self.started), 60)
        return f"{minutes:02d}:{seconds:02d}"

    def refresh(self):
        while True:
            try:
                stage, completed, total, activity = self.events.get_nowait()
            except Empty:
                break
            self.stage, self.activity, self.count = stage, activity, ""
            if total:
                self.bar.stop()
                self.bar.configure(mode="determinate", maximum=total, value=completed)
                self.count = f"   {completed}/{total}장   {completed * 100 // total}%"
            elif str(self.bar["mode"]) != "indeterminate":
                self.bar.configure(mode="indeterminate", value=0, maximum=100)
                self.bar.start(25)
        if self.activity:
            try:
                with self.activity.open("rb") as stream:
                    tool = activity_label(stream.read(64).decode("ascii"))
                if tool:
                    self.stage = "Codex 최근 작업 · " + tool
            except (OSError, UnicodeError):
                pass
        self.label.configure(text=f"{self.stage}{self.count}    {self.elapsed()}")

    def finish(self, success):
        self.bar.stop()
        self.bar.configure(mode="determinate", maximum=100, value=100 if success else 0)
        result = "완료" + self.count if success else "중단"
        self.label.configure(text=f"{result}    {self.elapsed()}" if self.started is not None else "")
        self.started = None
