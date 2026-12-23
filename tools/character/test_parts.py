import io
from pathlib import Path
import tempfile
import unittest

from PIL import Image, ImageDraw

from parts import split
from pipeline import views


class PartTests(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.folder = Path(root.name)
        self.source = self.folder / "body.png"
        image = Image.new("RGBA", (768, 320))
        draw = ImageDraw.Draw(image)
        for i in range(4):
            x = 96 + i*192
            color = (i*50, 100, 100, 255)
            draw.ellipse((x-60, 10, x+60, 137), fill=color)
            draw.rectangle((x-15, 126, x+15, 160), fill=color)
            draw.rectangle((x-55, 150, x+55, 220), fill=color)
            draw.rectangle((x-32, 220, x+32, 309), fill=color)
        image.save(self.source)

    def test_landmarks_and_view_order(self):
        neck, waist = split(self.source, self.folder)
        self.assertTrue(0.50 <= neck <= 0.60, neck)
        self.assertTrue(0.24 <= waist <= 0.32, waist)
        for name in ("head", "upper", "lower"):
            images, opaque = views(self.folder / (name+".png"))
            self.assertFalse(opaque)
            for i, data in enumerate(images):
                with Image.open(io.BytesIO(data)) as frame:
                    self.assertEqual(frame.getpixel((frame.width//2, frame.height//2))[0], i*50)

    def test_override(self):
        self.assertEqual(split(self.source, self.folder, (0.62, 0.32)), (0.62, 0.32))
        for invalid in ((0.32, 0.62), (0.4, 0.39), (1.4, 0.5), (0.6, float("nan"))):
            with self.assertRaises(ValueError):
                split(self.source, self.folder, invalid)

    def test_opaque(self):
        Image.new("RGB", (768, 320), "white").save(self.source)
        with self.assertRaisesRegex(ValueError, "transparent"):
            split(self.source, self.folder)

    def test_keep_original(self):
        path = self.folder / "upper.png"
        self.source.rename(path)
        original = path.read_bytes()
        with self.assertRaisesRegex(ValueError, "replace"):
            split(path, self.folder)
        self.assertEqual(path.read_bytes(), original)
        self.assertFalse((self.folder / "head.png").exists())


if __name__ == "__main__":
    unittest.main()
