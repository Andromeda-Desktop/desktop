"""Locate the 720x1280 portrait SMPTE fixture in the actual window; report screen-space geometry."""

import re
import sys

from PIL import Image

# Ignore a few transition pixels from H.264 chroma subsampling. Locate cyan, green, magenta and red;
# yellow and blue are independently checked afterwards, not selected as matching pixels.
STRIPES = re.compile(rb"(\x03{8,}).{0,4}?(\x02{8,}).{0,4}?(\x05{8,}).{0,4}?(\x04{8,})", re.S)


def locate(image):
    w, h = image.size
    rgb = image.convert("RGB")
    colors = bytes(4 * (r > 150) + 2 * (g > 150) + (b > 150) for r, g, b in rgb.getdata())
    for y in range(0, h, 4):
        for match in STRIPES.finditer(colors[y*w:(y+1)*w]):
            widths = [len(match[i]) for i in range(1, 5)]
            if max(widths) - min(widths) > 4:
                continue
            cyan, green, _, red = [(match.start(i) + match.end(i)) / 2 for i in range(1, 5)]
            vw = round((red - cyan) * 7 / 3)
            vh = round(vw * 1280 / 720)
            left, mid = round(green - vw / 2), int(green)
            top = y
            while top > 0 and colors[(top-1)*w+mid] == 2:
                top -= 1
            if not (0 <= left and left+vw <= w and top+vh <= h):
                continue
            # The test card has tall bands; a single line of UI icons must not qualify.
            if colors[(top + vh//3)*w+mid] != 2:
                continue
            a, b = (rgb.getpixel((left + n*vw//14, top + vh//3)) for n in (3, 13))
            if not (a[0] > 150 and a[1] > 150 and a[2] < 60 and b[0] < 60 and b[1] < 60 and b[2] > 150):
                raise ValueError(f"wrong SMPTE pixels: yellow={a}, blue={b}")
            return left, top, vw, vh
    raise ValueError("no portrait SMPTE frame inside the mapped Link window")


if __name__ == "__main__":
    x, y, w, h = map(int, sys.argv[2:])
    with Image.open(sys.argv[1]) as screen:
        left, top, vw, vh = locate(screen.crop((x, y, x+w, y+h)))
    print(x+left, y+top, vw, vh)
