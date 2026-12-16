#!/usr/bin/env python3
"""Make the Calendar replay's agenda text readable over the glass gradient."""

import sys

from PIL import Image, ImageChops, ImageFilter


def main():
    source, prefix = sys.argv[1:]
    with Image.open(source) as image:
        gray = image.convert("L")
    width, height = gray.size
    # The taller crop includes all three rows. The shorter title column excludes
    # the top seam, which can obscure the only row of a short agenda.
    crops = {
        "agenda": (10, max(0, height - 137), width - 37, height - 7),
        "agenda-tight": (10, max(0, height - 95), min(210, width - 10), height - 7),
    }
    for label, region in crops.items():
        crop = gray.crop(region)
        residual = ImageChops.subtract(crop.filter(ImageFilter.GaussianBlur(6)), crop)
        ink = residual.point(lambda pixel: 0 if pixel >= 7 else 255)
        ink.resize((crop.width * 4, crop.height * 4), Image.Resampling.NEAREST).save(f"{prefix}-{label}.png")


if __name__ == "__main__":
    main()
