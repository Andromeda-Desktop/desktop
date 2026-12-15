"""Check viewer-audit.sh browse.png and collapsed.png (595 pt page, 1x)."""

import re
import subprocess
import sys
from io import BytesIO
from itertools import groupby

from PIL import Image, ImageOps


def check(path):
    image = Image.open(path).convert("RGB")
    width, height = image.size
    # A white page against the dark canvas, sampled below the toolbar.
    spans = []
    for y in range(height // 3, height * 2 // 3, 3):
        pixels = image.crop((0, y, width, y + 1)).getdata()
        spans.extend(sum(1 for _ in p) for white, p in groupby(pixels, key=lambda rgb: min(rgb) > 235) if white)
    drawn = max(spans)
    assert drawn > width // 2, (path, "no full page", drawn)
    header = ImageOps.grayscale(image.crop((0, 0, width, height // 7)))
    buffer = BytesIO()
    ImageOps.invert(header).resize((header.width * 3, header.height * 3)).save(buffer, format="PNG")
    text = subprocess.check_output(["tesseract", "stdin", "stdout", "--psm", "11"], input=buffer.getvalue()).decode()
    labels = re.findall(r"(\d{2,3})\s*%", text)
    assert len(labels) == 1, (path, "expected one zoom label", text)
    measured = 100 * drawn / 595
    assert abs(measured - int(labels[0])) < 1.0, (path, measured, labels)
    print(f"{path}: {drawn} pixels, {labels[0]}%")
    return drawn


if __name__ == "__main__":
    _, browse, collapsed = sys.argv
    assert check(collapsed) > check(browse)
