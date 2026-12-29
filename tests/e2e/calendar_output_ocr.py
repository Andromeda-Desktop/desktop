#!/usr/bin/env python3
"""Extract Calendar agenda ink and compare same-run captions across glass backdrops."""

import math
import sys

from PIL import Image, ImageChops, ImageFilter

# The timer card under the agenda, without a timer, and the gap above it.
TIMER_CARD = 92


def extract_agenda(source, prefix):
    with Image.open(source) as image:
        gray = image.convert("L")
    width, height = gray.width, gray.height - TIMER_CARD
    # The taller crop includes all three rows. The shorter title column excludes
    # the top seam, which can obscure the only row of a short agenda.
    crops = {
        "agenda": (10, max(0, height - 137), width - 37, height - 7),
        "agenda-tight": (10, max(0, height - 95), min(210, width - 10), height - 7),
    }
    # The cards are module glass: white ink in both schemes.
    for label, region in crops.items():
        crop = gray.crop(region)
        residual = ImageChops.subtract(crop, crop.filter(ImageFilter.GaussianBlur(6)))
        # Smooth and grey: in hard blocks the reader takes a thin "o" for a "c".
        ink = residual.resize((crop.width * 4, crop.height * 4), Image.Resampling.LANCZOS)
        ink.point(lambda pixel: 255 - min(255, pixel * 4)).save(f"{prefix}-{label}.png")

def load_ink(path):
    with Image.open(path) as image:
        gray = image.convert("L")
    # Remove the slowly changing backdrop, preserving the text stroke shapes.
    return ImageChops.subtract(gray, gray.filter(ImageFilter.GaussianBlur(3)))


def crop_text(ink, role):
    # The isolated runner uses a fixed width, scale and theme on both outputs.
    # Day and first event start below the fixed-height month card; the final
    # event has a fixed inset from the bottom of the fully scrolled agenda.
    h = ink.height - TIMER_CARD
    box = {
        "month": (17, 15, 169, 41),
        "day": (10, 368, 190, 392),
        "first": (26, 402, 140, 426),
        "last": (26, h - 57, 132, h - 39),
    }[role]
    if box[0] < 0 or box[1] < 0 or box[2] > ink.width or box[3] > h:
        raise ValueError(f"{role} is outside the panel capture")
    return ink.crop(box).tobytes()


def compare_ink(before_path, after_path, roles):
    before, after = load_ink(before_path), load_ink(after_path)
    if before.width != after.width or not roles:
        return False
    ok = True
    for role in roles:
        a, b = crop_text(before, role), crop_text(after, role)
        squared_a = sum(p * p for p in a)
        squared_b = sum(p * p for p in b)
        score = (
            sum(x * y for x, y in zip(a, b)) / math.sqrt(squared_a * squared_b)
            if squared_a and squared_b
            else 0.0
        )
        # Original and retargeted glyphs compare above 0.99; the wrong-day and
        # unscrolled rows are far below. Blank patches must never compare equal.
        print(f"{role}: {score:.4f}")
        ok = ok and score >= 0.90
    return ok


def main(args):
    if args[0] == "--match":
        return 0 if compare_ink(args[1], args[2], args[3:]) else 1
    extract_agenda(*args)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
