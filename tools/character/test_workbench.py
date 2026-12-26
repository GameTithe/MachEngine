import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from PIL import Image


@unittest.skipUnless(sys.platform == "win32", "Windows Tk")
class AutomaticTests(unittest.TestCase):
    def setUp(self):
        import tkinter as tk
        from studio import Studio
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.job = Path(tmp.name)
        self.root = tk.Tk()
        self.root.withdraw()
        self.addCleanup(self.root.destroy)
        self.ui = Studio(self.root, self.job)

    def test_single_rejects_empty_and_conflicting_window(self):
        from workbench import lock_job
        self.ui.start.invoke()
        self.assertFalse(self.ui.queue.items)
        with self.assertRaises(RuntimeError):
            lock_job(self.job)
        self.ui.prompt.insert("1.0", "기사")
        self.ui.count.set("0")
        self.ui.start.invoke()
        self.assertFalse(self.ui.queue.items)

    def test_single_model_category_and_visible_reference(self):
        from categories import CATEGORIES
        ui = self.ui
        self.assertEqual(ui.category_key(), "character")
        image = self.job / "old.png"
        Image.new("RGB", (80, 60)).save(image)
        ui.set_image(str(image), restored=True)
        self.assertIn("이전 원화", ui.pick_button.cget("text"))
        ui.category.current(tuple(CATEGORIES).index("weapon"))
        ui.choose_category()
        self.assertFalse(ui.image)
        self.assertEqual(ui.category_hint.cget("text"), CATEGORIES["weapon"].hint)
        ui.prompt.insert("1.0", "황금 검")
        with patch.object(ui, "advance"):
            ui.start.invoke()
        item, = ui.queue.items
        self.assertEqual(item["category"], "weapon")
        self.assertEqual(item["image"], "")
        self.assertEqual(ui.todo, [item["id"]])

    def test_mixed_queue_preserves_categories_and_selection(self):
        from categories import CATEGORIES
        ui = self.ui
        ui.mode.set("bulk")
        ui.layout()
        ui.prompt.insert("1.0", "기사")
        first, = ui.enqueue()
        ui.active = first
        ui.category.current(tuple(CATEGORIES).index("prop"))
        ui.choose_category()
        ui.count.set("2")
        ui.prompt.insert("1.0", "항아리")
        a, b = ui.enqueue()
        self.assertIs(ui.selected(), first)
        self.assertEqual([i["category"] for i in ui.queue.items], ["character", "prop", "prop"])
        for item in [a, b]:
            self.assertEqual(ui.tree.set(item["id"], "category"), CATEGORIES["prop"].label)
        ui.select(b)
        ui.inspect()
        self.assertIn(CATEGORIES["prop"].label, ui.status.get())
        self.assertIn("항아리", ui.status.get())
        ui.todo = [a["id"]]
        with patch.object(ui, "next_step"):
            ui.advance()
        self.assertIs(ui.active, a)
        self.assertIs(ui.selected(), b)
        self.assertEqual(ui.category_key(), "prop")

    def test_legacy_tree_entries_default_to_character(self):
        from categories import CATEGORIES
        self.ui.prompt.insert("1.0", "기사")
        item, = self.ui.enqueue()
        legacy = dict(item)
        legacy.pop("category", None)
        self.ui.render(legacy)
        self.assertEqual(self.ui.tree.set(item["id"], "category"), CATEGORIES["character"].label)

    def test_input_and_bulk_removal(self):
        ui = self.ui
        image = self.job / "input.png"
        Image.new("RGB", (80, 60)).save(image)
        ui.mode.set("bulk")
        ui.layout()
        ui.set_image(str(image))
        ui.prompt.insert("1.0", "기사")
        ui.count.set("2")
        ui.add.invoke()
        ui.prompt.insert("1.0", "마법사")
        ui.add.invoke()
        first, second, last = ui.queue.items
        self.assertEqual(first["image"], second["image"])
        self.assertFalse(last["image"])
        self.assertEqual(last["count"], 1)
        ui.remove()
        self.assertEqual(ui.queue.items, [first, second])
        self.assertEqual(len(ui.tree.get_children()), 2)

    def test_error_continues_and_retries(self):
        ui = self.ui
        ui.prompt.insert("1.0", "기사")
        ui.count.set("2")
        with patch("workbench.subprocess.Popen", side_effect=OSError("error")) as spawn:
            ui.start.invoke()
            self.root.after(50, self.root.quit)
            self.root.mainloop()
            self.assertEqual(spawn.call_count, 2)
        self.assertEqual([i["status"] for i in ui.queue.items], ["failed", "failed"])
        ui.retry()
        self.assertEqual(ui.queue.items[-1]["status"], "pending")
        self.assertIsNone(ui.active)

    def test_pause_keeps_remaining_entries_pending(self):
        ui = self.ui
        ui.mode.set("bulk")
        ui.prompt.insert("1.0", "기사")
        ui.count.set("3")
        a, b, c = ui.enqueue()
        with patch("workbench.subprocess.Popen") as spawn:
            spawn.return_value.poll.return_value = 1
            ui.start.invoke()
            self.assertIs(ui.active, a)
            ui.pause.invoke()
            self.root.after(550, self.root.quit)
            self.root.mainloop()
            self.assertEqual(spawn.call_count, 1)
        self.assertIsNone(ui.active)
        self.assertEqual([i["status"] for i in (a, b, c)], ["failed", "pending", "pending"])
