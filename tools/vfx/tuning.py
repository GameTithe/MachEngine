"""Native Aether controls and layer visibility. Locks apply to local and Codex edits."""
import tkinter as tk
from tkinter import ttk

import effect


class Tuning(ttk.Frame):
    def __init__(self, parent, on_edit):
        super().__init__(parent)
        self.data = None
        self.layers, self.controls = {}, {}
        ttk.Label(self, text="레이어 및 속성", style="Title.TLabel").pack(anchor="w", pady=(0, 7))
        rows = ttk.Frame(self)
        rows.pack(fill="both", expand=True)
        bar = ttk.Scrollbar(rows)
        bar.pack(side="right", fill="y")
        self.tree = ttk.Treeview(rows, show="headings", columns=("name", "enabled", "locked"),
                                 height=3, selectmode="browse", yscrollcommand=bar.set)
        self.tree.pack(fill="both", expand=True)
        for key, title, size in (("name", "레이어", 110), ("enabled", "표시", 50), ("locked", "잠금", 50)):
            self.tree.heading(key, text=title)
            self.tree.column(key, width=size, minwidth=size, stretch=key == "name",
                             anchor="w" if key == "name" else "center")
        bar.configure(command=self.tree.yview)
        self.tree.bind("<Button-1>", self.toggle)
        self.tree.bind("<space>", lambda e: self.change(self.tree.focus(), "locked"))
        ttk.Label(self, text="표시나 잠금 칸을 클릭해 전환합니다.", style="Muted.TLabel").pack(anchor="w", pady=5)
        self.control = ttk.Combobox(self, state="readonly", width=22)
        self.control.pack(fill="x")
        self.control.bind("<<ComboboxSelected>>", lambda e: self.selected())
        slider = ttk.Frame(self)
        slider.pack(fill="x", pady=5)
        self.amount = tk.DoubleVar()
        self.value = tk.StringVar()
        self.scale = ttk.Scale(slider, variable=self.amount, command=self.set_value)
        self.scale.pack(side="left", fill="x", expand=True)
        ttk.Label(slider, textvariable=self.value, width=7, anchor="e").pack(side="right")
        fields = ttk.Frame(self)
        fields.pack(fill="x", pady=5)
        self.seed, self.speed = tk.StringVar(), tk.StringVar()
        for label, key, width in [("시드", self.seed, 11), ("기본 배속", self.speed, 6)]:
            ttk.Label(fields, text=label).pack(side="left", padx=(0, 4))
            ttk.Entry(fields, textvariable=key, width=width).pack(side="left", fill="x", expand=True, padx=(0, 6))
        ttk.Button(self, text="수정본 렌더", command=on_edit).pack(fill="x", pady=(5, 0))

    def reset(self, data, locked):
        from registry import parse
        self.data = data
        self.doc = parse(data)
        self.layers, self.controls = {}, {}
        self.tree.delete(*self.tree.get_children())
        for layer in self.doc.get("layers", []):
            name = layer["id"]
            self.layers[name] = dict(enabled=layer.get("enabled", True), locked=name in locked)
            self.tree.insert("", "end", iid=name, values=[layer.get("name", name), "", ""])
            self.row(name)
        self.specs = {c["id"]: c for c in self.doc.get("controls", [])}
        for name, spec in self.specs.items():
            self.controls[name] = spec.get("value", spec.get("default", 1))
        self.control["values"] = [spec.get("label", key) for key, spec in self.specs.items()]
        if self.controls:
            self.control.current(0)
        else:
            self.control.set("기본 배속과 시드로 조절")
        self.selected()
        self.seed.set(str(self.doc.get("seed", 1)))
        self.speed.set(str(self.doc.get("time_scale", 1)))

    def row(self, name):
        for key, on, off in [("enabled", "표시", "숨김"), ("locked", "잠금", "–")]:
            self.tree.set(name, key, on if self.layers[name][key] else off)

    def toggle(self, event):
        col = self.tree.identify_column(event.x)
        name = self.tree.identify_row(event.y)
        if col in ("#2", "#3"):
            self.change(name, "enabled" if col == "#2" else "locked")

    def change(self, name, key):
        if name:
            layer = self.layers[name]
            layer[key] = not layer[key]
            self.row(name)

    def locked(self):
        return [name for name, state in self.layers.items() if state["locked"]]

    def selected(self):
        if not self.controls:
            self.scale.state(["disabled"])
            self.value.set("–")
            return
        self.scale.state(["!disabled"])
        key = list(self.controls)[self.control.current()]
        spec = self.specs[key]
        self.scale.configure(from_=spec.get("min", 0), to=spec.get("max", 3))
        self.amount.set(self.controls[key])
        self.value.set(f"{self.controls[key]:.4g}" + spec.get("unit", ""))

    def set_value(self, value):
        if self.controls:
            key = list(self.controls)[self.control.current()]
            spec = self.specs[key]
            step = spec.get("step", 0.01) or 0.01
            self.controls[key] = max(spec.get("min", 0), min(spec.get("max", 3),
                                     round(round(float(value) / step) * step, 6)))
            self.value.set(f"{self.controls[key]:.4g}" + spec.get("unit", ""))

    def changes(self):
        original = self.doc
        seed, speed = int(self.seed.get()), float(self.speed.get())
        controls = {k: v for k, v in self.controls.items()
                    if v != self.specs[k].get("value", self.specs[k].get("default", 1))}
        layers = {x["id"]: self.layers[x["id"]]["enabled"] for x in original.get("layers", [])
                  if self.layers[x["id"]]["enabled"] != x.get("enabled", True)}
        if not controls and not layers and seed == original.get("seed", 1) and speed == original.get("time_scale", 1):
            return self.data
        return effect.edit(self.data, controls=controls, layers=layers, seed=seed, speed=speed)
