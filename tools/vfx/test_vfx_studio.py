from pathlib import Path
import sys
import tempfile
from threading import Event
import time
import tkinter as tk
import unittest
from unittest.mock import ANY, patch

import effect
from studio import Studio


@unittest.skipUnless(sys.platform == "win32" and effect.BINARY.is_file(), "Windows Tk와 AetherFX 필요")
class WorkbenchTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.project = Path(temp.name) / "마하 게임"
        self.project.mkdir()
        (self.project / "project.maha.json").write_text("{}")
        self.root = tk.Tk()
        self.root.withdraw()
        self.root.attributes("-alpha", 0.0)
        self.addCleanup(self.root.destroy)
        with patch("registry.Path.home", return_value=Path(temp.name)):
            self.ui = Studio(self.root, self.project, auto=False)
        self.errors = []
        self.root.report_callback_exception = lambda typ, value, tb: self.errors.append(value)
        self.ui.error = self.errors.append

    def settle(self):
        deadline = time.monotonic() + 30
        while self.ui.job and time.monotonic() < deadline:
            self.root.update()
            time.sleep(0.02)
        self.root.update()
        self.assertFalse(self.ui.job)
        self.assertEqual(self.errors, [])

    def example(self):
        self.ui.example.set("sword_strike")
        self.ui.demo()
        self.settle()

    def test_measured_progress_and_new_request(self):
        progress = self.ui.progress
        report = progress.begin("준비")
        activity = self.project / "activity.txt"
        report("Codex 응답 대기", activity=activity)
        progress.refresh()
        self.assertNotIn("%", progress.label["text"])
        self.assertEqual(str(progress.bar["mode"]), "indeterminate")
        activity.write_text("create_node")
        progress.refresh()
        self.assertIn("그래프 편집", progress.label["text"])
        activity.write_text("render_preview")
        progress.refresh()
        self.assertIn("미리보기", progress.label["text"])
        report("렌더", 19, 38)
        progress.refresh()
        self.assertIn("19/38장   50%", progress.label["text"])
        self.assertEqual(str(progress.bar["mode"]), "determinate")
        progress.finish(False)
        self.assertEqual(progress.bar["value"], 0)
        progress.begin("새 요청")
        report("이전 요청", 38, 38)
        progress.refresh()
        self.assertIn("새 요청", progress.label["text"])
        self.assertNotIn("%", progress.label["text"])
        progress.finish(True)

    def test_missing_revision_does_not_stop_a_running_job(self):
        ui = self.ui
        release = Event()
        results = []
        ui.start("렌더", lambda report: release.wait(5), results.append)
        try:
            with patch.object(ui, "error") as error:
                ui.select("20261227-120000-deadbeef")
                error.assert_called_once()
            ui.progress.refresh()
            self.assertIn("렌더", ui.progress.label["text"])
        finally:
            release.set()
        self.settle()
        self.assertEqual(results, [True])
        self.assertIn("완료", ui.progress.label["text"])

    def test_storyboard_preview_and_reopen(self):
        ui = self.ui
        self.example()
        self.assertIn("38/38장   100%", ui.progress.label["text"])
        board = ui.work / "boards" / "sample.png"
        board.parent.mkdir()
        board.write_bytes((ui.work / ui.key / "peak.png").read_bytes())
        ui.prompt.insert("1.0", "푸른 잔광")
        with patch("studio.author.concept", return_value=board) as create, \
                patch("studio.messagebox.askokcancel", return_value=True):
            ui.ai(True)
            self.settle()
            create.assert_called_once_with(ui.work, "푸른 잔광", None, progress=ANY)
        self.assertIn("콘티 완성", ui.status.get())
        data = ui.reference
        ui.set_ref(None)
        with patch("studio.filedialog.askopenfilename", return_value=str(board)) as pick:
            ui.boards()
            self.settle()
            self.assertEqual(pick.call_args.kwargs["initialdir"], board.parent)
        self.assertEqual(ui.reference, data)

    def test_select_render_replay_compare_and_restore(self):
        self.example()
        ui = self.ui
        base = ui.key
        self.root.geometry("1090x675")
        self.root.deiconify()
        self.root.after(180, self.root.quit)
        self.root.mainloop()
        player = ui.preview
        player.paint()
        self.assertEqual(len(player.images), 1)
        player.pin()
        ui.tuning.control.current(3)
        ui.tuning.selected()
        ui.tuning.set_value("75")
        self.assertFalse(ui.reviewed())
        ui.revise()
        self.settle()
        self.assertNotEqual(ui.key, base)
        self.assertEqual(ui.tuning.controls["hue"], 75)
        player.mode.set("비교")
        player.change_mode()
        player.step(1)
        self.assertEqual(len(player.images), 2)
        self.assertEqual(player.index, player.info["peak"] + 1)
        for mode in ("6방향", "시간별 컷"):
            player.mode.set(mode)
            player.change_mode()
            self.assertEqual(len(player.images), 1)
        player.toggle()
        self.root.after(90, self.root.quit)
        self.root.mainloop()
        player.pause()
        ui.select(base)
        self.assertEqual(ui.tuning.controls["hue"], 0)
        ui.set_ref((ui.work / ui.key / "peak.png").read_bytes(), "참고")
        self.root.update()
        self.assertGreater(player.stage.winfo_height(), 180)
        self.assertGreater(ui.assets.winfo_height(), 20)
        self.assertGreater(ui.pic.winfo_height(), 35)
        self.assertEqual(self.errors, [])
        self.assertFalse((self.project / "assets").exists())

    def test_registration_requires_approval_and_uses_current_event(self):
        self.example()
        ui = self.ui
        ui.id.set("slash")
        ui.loop.set(True)
        ui.trigger.current(1)
        ui.trigger_change()
        self.assertFalse(ui.loop.get())
        self.assertTrue(ui.repeat.instate(["disabled"]))
        ui.offset[2].set("1.2")
        with patch("studio.messagebox.askokcancel", return_value=False):
            ui.publish()
        self.assertFalse((self.project / "assets").exists())
        with patch("studio.messagebox.askokcancel", return_value=True):
            ui.publish()
            item, = ui.reg.snapshot()[0]
            self.assertEqual(item["trigger"], "attack_started")
            self.assertEqual(item["offset"], [0, 0, 1.2])
            ui.id.set("other")
            ui.load_asset()
            self.settle()
            self.assertEqual(ui.id.get(), "slash")
            ui.manage(False)
            self.assertFalse(ui.reg.snapshot()[0][0]["enabled"])
            ui.manage(True)
            self.assertEqual(ui.reg.snapshot()[0], [])
            self.assertTrue(ui.reg.effect(item))

    def test_ai_uses_approved_draft_and_locks_only_after_confirmation(self):
        self.example()
        ui = self.ui
        ui.prompt.insert("1.0", "검기만 바꿔줘")
        ui.tuning.change("impact", "locked")
        with patch("studio.author.generate", return_value=ui.preview.info) as generate:
            with patch("studio.messagebox.askokcancel", return_value=False):
                ui.ai(False)
            self.assertTrue(ui.modify.get())
            generate.assert_not_called()
            with patch("studio.messagebox.askokcancel", return_value=True):
                ui.ai(False)
            self.settle()
            generate.assert_called_once_with(ui.work, "검기만 바꿔줘", None, ui.tuning.data,
                                             parent=ui.key, locked=["impact"], progress=ANY)


if __name__ == "__main__":
    unittest.main()
