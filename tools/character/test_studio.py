"""Exercise workbench state with a hidden, real Tk window on Windows."""
from pathlib import Path
import sys
import tempfile
import unittest

from PIL import Image


@unittest.skipUnless(sys.platform == "win32", "Windows UI")
class WorkbenchTests(unittest.TestCase):
    def test_invalidate_dependents_and_restore(self):
        import tkinter as tk
        from studio import ManualStudio as Studio
        window = tk.Tk()
        window.withdraw()
        self.addCleanup(window.destroy)
        with tempfile.TemporaryDirectory() as directory:
            job = Path(directory)
            sheet = job/"views.png"
            Image.new("RGB", (512, 100), "white").save(sheet)
            panel = Studio(window, job)
            panel.prompt.insert(0, "기존 캐릭터 설명")
            panel.save_prompt()
            panel.accept("sheet", sheet)
            panel.accept("head", sheet)
            panel.accept("hands", sheet)
            restored = Studio(window, job)
            self.assertEqual(restored.inputs, panel.inputs)
            self.assertEqual(restored.prompt.get(), "기존 캐릭터 설명")
            restored.accept("sheet", sheet)
            self.assertEqual(restored.inputs, {"prompt": "기존 캐릭터 설명", "sheet": str(sheet)})
            restored.quality.set("ultra")
            restored.build()
            self.assertIsNone(restored.process)
            self.assertIn("ultra", restored.status.get())
            restored.accept("concept", sheet)
            self.assertEqual(restored.inputs, {"prompt": "기존 캐릭터 설명", "concept": str(sheet)})
