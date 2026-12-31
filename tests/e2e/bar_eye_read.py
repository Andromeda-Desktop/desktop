"""Reads the eye of Show Desktop from a picture of the bar: bar_eye_read.py PICTURE. Prints a line of JSON:
x, y: the middle of the visor; look: how far the pupils stand from it, along the bar and down, in pixels; tall: their
height; face: smile, open or shut. Nothing when no eye shows."""
import json
import sys

from PIL import Image

picture = Image.open(sys.argv[1]).convert("RGB")
width, height = picture.size
pixels = picture.load()


def is_lit(colour):
    """The teal of the pupils, half blended with the visor too; a blue sky has more blue than green."""
    red, green, blue = colour
    return green >= 130 and green - red >= 55 and abs(green - blue) <= 25 and blue <= green


lit = [(x, y) for y in range(height) for x in range(width) if is_lit(pixels[x, y])]
if not lit:
    sys.exit(0)
# The visor: the dark run around the lit pixels, row by row and column by column.
middle_x = sum(x for x, _ in lit) // len(lit)
near_lit = [(x, y) for x, y in lit if abs(x - middle_x) < 40]
row = near_lit[len(near_lit) // 2][1]


def inside(x, y):
    return 0 <= x < width and 0 <= y < height and min(pixels[x, y]) < 195


left = right = middle_x
while inside(left - 1, row):
    left -= 1
while inside(right + 1, row):
    right += 1
top = bottom = row
while inside(middle_x, top - 1):
    top -= 1
while inside(middle_x, bottom + 1):
    bottom += 1
xs = [x for x, _ in near_lit]
ys = [y for _, y in near_lit]
x, y = (left + right) / 2, (top + bottom) / 2
tall = max(ys) - min(ys) + 1
half = [lit_x for lit_x in xs if lit_x < sum(xs) / len(xs)]
eye_width = max(half) - min(half) + 1 if half else 0
face = "open" if eye_width <= 4 else "shut" if tall <= 3 else "smile"
print(json.dumps({"x": x, "y": y, "look": [(min(xs) + max(xs)) / 2 - x, (min(ys) + max(ys)) / 2 - y],
                  "tall": tall, "wide": eye_width, "face": face}))
