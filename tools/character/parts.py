"""Prepare four-view Pixal inputs from an aligned, transparent A-pose sheet."""
import io
from pathlib import Path

from PIL import Image


def _landmarks(frames):
    # Normalize heights first. A turntable's apparent width changes with azimuth.
    heights = 200
    profiles = []
    for frame in frames:
        alpha = frame.getchannel("A").resize((frame.width, heights), Image.Resampling.NEAREST)
        width = []
        for y in reversed(range(heights)):
            box = alpha.crop((0, y, alpha.width, y + 1)).getbbox()
            width.append((box[2] - box[0]) / frame.width if box else 0)
        profiles.append(width)

    mean = [sum(row) / len(row) for row in zip(*profiles)]
    # A narrow slice bordered by both a wider head and broader shoulders.
    def neck_score(z):
        valley = sum(mean[z-1:z+2]) / 3
        return min(max(mean[z-22:z-5]), max(mean[z+5:z+23])) - valley

    neck = max(range(94, 177), key=neck_score)
    if neck_score(neck) < 0.04:
        raise ValueError("Neck not visible in silhouette; provide explicit cuts")

    # At the lowest fingertips the front/back span jumps sharply. Keep hands
    # on the torso. If no jump is visible, use the waist valley instead.
    neck = min(range(neck - 8, min(neck + 15, 181)), key=lambda z: sum(mean[z-1:z+2]))
    front = [(a+b)/2 for a, b in zip(profiles[0], profiles[2])]
    candidates = range(round(neck * 0.42), round(neck * 0.68))
    jump = max(candidates, key=lambda z: front[z+1]-front[z])
    if front[jump+1]-front[jump] >= 0.10:
        waist = jump-6  # Side-view fingertips often sit slightly lower.
    else:
        waist = min(candidates, key=lambda z: mean[z]+abs(z/neck-0.56))
    return (neck + 0.5) / heights, (waist + 0.5) / heights


def split(sheet: Path, directory: Path,
          cuts: tuple[float, float] | None = None) -> tuple[float, float]:
    """Write head, upper, lower sheets. Cuts are heights from the soles."""
    from pipeline import views, write

    chunks, opaque = views(sheet)
    if opaque:
        raise ValueError("Part generation requires a transparent four-view sheet")
    frames = [Image.open(io.BytesIO(data)).convert("RGBA") for data in chunks]
    neck, waist = cuts if cuts is not None else _landmarks(frames)
    if not (0.1 <= waist <= neck - 0.08 and neck <= 0.94):
        raise ValueError("Expected 0.1 <= waist <= neck - 0.08 and neck <= 0.94")
    directory.mkdir(parents=True, exist_ok=True)
    # Shared edge rows provide small overlaps. Never include the fingertips
    # in both the torso and legs, which would create floating hand fragments.
    ranges = {"head": (neck - 0.004, 1), "upper": (waist - 0.01, neck + 0.004),
              "lower": (0, waist)}
    outputs = {}
    for name, (bottom, top) in ranges.items():
        cells = []
        for frame in frames:
            h = frame.height
            part = frame.crop((0, round(h*(1-top)), frame.width, round(h*(1-bottom))))
            box = part.getchannel("A").getbbox()
            if not box or box[3] - box[1] < 16:
                raise ValueError(f"Missing or undersized {name} view")
            cells.append(part.crop(box))
        width = max(cell.width for cell in cells) + 16
        height = max(cell.height for cell in cells) + 16
        width = max(width, 64, (height+3)//4)
        row = Image.new("RGBA", (width*4, max(64, height)))
        for i, cell in enumerate(cells):
            row.paste(cell, (width*i + (width-cell.width)//2, (row.height-cell.height)//2))
        path = directory / f"{name}.png"
        if path.resolve() == sheet.resolve():
            raise ValueError("Part output would replace original sheet")
        buf = io.BytesIO()
        row.save(buf, "PNG")
        outputs[path] = buf.getvalue()
    for path, data in outputs.items():
        write(path, data)
    return neck, waist
