#!/usr/bin/env python3
"""Makes the fonts that stand in for Preeti, Himali, Bishall and their kin: python3 make.py NOTO_DIR OUT_DIR

Those Nepali fonts from before Unicode draw Devanagari in the places of Latin letters. Where one is missing, a file
written in it shows "g]kfn" for "नेपाल". These draw the same letters under the same keys, as wide and as high as Preeti
does, with the shapes of Noto Serif Devanagari (NotoSerifDevanagari-Regular.ttf and -Bold.ttf in NOTO_DIR, under the
SIL Open Font License, as the results are). Needs fonttools, uharfbuzz and skia-pathops. The files are in the
repository, so a build needs none of them.
"""

import os
import sys

import pathops
import uharfbuzz as hb
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

HALANT, JOINER = "\u094d", "\u200d"
HEAD = 500  # where the line over the letters ends
# The last one has the short and the long u the other way round.
FAMILIES = (("Andromeda Preeti Keys", 2), ("Andromeda Himali Keys", 3), ("Andromeda Bishall Keys", 3))


def letters():
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "letters.txt"), encoding="utf-8") as lines:
        for line in lines:
            if line.startswith("#"):
                continue
            kind, text, preeti, himali, width, box = (part.strip() for part in line.split("|"))
            keys = [[] if one == "-" else [int(key, 16) for key in one.split(",")] for one in (preeti, himali)]
            yield (kind, "" if text == "-" else text.replace("~", JOINER), *keys, None if width == "-" else float(width),
                   None if box == "-" else [int(at) for at in box.split(",")])


def moved(path, sx=1, sy=1, dx=0, dy=0):
    out = pathops.Path()
    path.draw(TransformPen(out.getPen(), (sx, 0, 0, sy, dx, dy)))
    return out


def joined(*paths):
    out = pathops.Path()
    for path in paths:
        path.draw(out.getPen())
    out.simplify(fix_winding=True)
    return out


def within(path, x0=-5000, y0=-5000, x1=5000, y1=5000):
    frame = pathops.Path()
    pen = frame.getPen()
    pen.moveTo((x0, y0))
    for corner in ((x0, y1), (x1, y1), (x1, y0)):
        pen.lineTo(corner)
    pen.closePath()
    return pathops.op(path, frame, pathops.PathOp.INTERSECTION, fix_winding=True)


def without(path, other, spread):
    """What `path` has more than `other`, with no slivers along the edges they share."""
    wide = joined(*(moved(other, dx=x, dy=y) for x in (-spread, 0, spread) for y in (-spread, 0, spread)))
    return pathops.op(path, wide, pathops.PathOp.DIFFERENCE, fix_winding=True)


class Shapes:
    """The outlines of Noto's letters, in Nepal's shapes where they differ from India's."""

    def __init__(self, path):
        self.font = TTFont(path)
        self.glyphs = self.font.getGlyphSet()
        self.order = self.font.getGlyphOrder()
        self.shaper = hb.Font(hb.Face(hb.Blob.from_file_path(path)))

    def glyph(self, name):
        path = pathops.Path()
        self.glyphs[name].draw(path.getPen(glyphSet=self.glyphs))
        path.simplify(fix_winding=True)
        return path, self.glyphs[name].width

    def text(self, text):
        run = hb.Buffer()
        run.add_str(text)
        run.guess_segment_properties()
        hb.shape(self.shaper, run)
        parts, x = [], 0
        for info, at in zip(run.glyph_infos, run.glyph_positions):
            name = self.order[info.codepoint]
            # Noto's shapes for Nepal, but for the 9, which Preeti writes as India does. Asked for its Nepali, it would
            # also leave letters apart that Preeti joins.
            if name != "uni096F" and f"{name}.NEP" in self.glyphs:
                name += ".NEP"
            if name != "space":
                parts.append(moved(self.glyph(name)[0], dx=x + at.x_offset, dy=at.y_offset))
            x += at.x_advance
        return joined(*parts), x

    def letter(self, text):
        if len(text) == 3 and text.startswith("ङ" + HALANT):  # joined below it
            first, width = self.text("ङ")
            second, below = self.text(text[2])
            top = first.bounds[3]
            small = within(second, y1=second.bounds[3] - 75)
            first = joined(within(first, y0=top - 60), within(moved(first, sy=0.62, dy=top * 0.38), y1=top - 20))
            return joined(first, moved(small, 0.62, 0.55, width * 0.5 - below * 0.31, -110)), width
        return self.text(text + JOINER if text.endswith(HALANT) else text)


def drawn(shapes, kind, text, width, box):
    """A letter's outline and its width."""
    scale = HEAD / shapes.glyph("uni0915")[0].bounds[3]
    if kind in ("letter", "stem", "before", "ya"):
        if kind == "letter":
            path, wide = shapes.letter(text)
            width = width or (box[2] if box else wide * scale * 0.9)
        elif kind == "ya":  # behind a letter with no stem
            path, wide = shapes.text("ट्य")
            before = shapes.glyph("uni091F")[1]
            path, wide = moved(within(path, x0=before), dx=-before), wide - before
        else:
            path, wide = shapes.glyph("uni093E" if kind == "stem" else "uni093F.01")
        return moved(path, width / wide, scale), width
    if kind == "arm":  # what makes ph of p
        plain, wide = shapes.glyph("uni092A")
        path = within(without(shapes.glyph("uni092B")[0], plain, 2), x0=wide - 140)
    elif kind == "slash":
        path = without(shapes.glyph("uni092A094D0930")[0], shapes.glyph("uni092A")[0], 4)
    elif kind == "roof":
        path = without(shapes.glyph("uni091F094D0930")[0], shapes.glyph("uni091F")[0], 4)
    elif kind in ("reph", "halant", "sign"):
        path = shapes.glyph({"reph": "uni0930094D", "halant": "uni094D"}.get(kind) or f"uni{ord(text):04X}")[0]
    else:
        path = shapes.text(text)[0]
    x0, y0, x1, y1 = path.bounds
    box = box or [60, y0 * scale, 60 + (x1 - x0) * scale, y1 * scale]
    least, most = (0.45, 1.1) if kind == "alone" else (0.55, 1.05)
    sx = max(least, min(most, (box[2] - box[0]) / (x1 - x0)))
    sy = max(least, min(most, (box[3] - box[1]) / (y1 - y0)))
    # A sign below hangs from its box's upper edge, everything else stands on the lower one.
    dy = box[3] - y1 * sy if kind != "alone" and box[1] < 0 and kind != "arm" else box[1] - y0 * sy
    path = moved(path, sx, sy, (box[0] + box[2]) / 2 - (x0 + x1) / 2 * sx, dy)
    if kind in ("reph", "slash", "roof", "halant") or (kind == "sign" and text not in "ीःऽ"):
        return path, 0
    return path, width or box[2] + 60


def make(shapes, family, keys_at, style, out):
    glyphs = {".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph()}
    widths = {".notdef": 500, "space": 330}
    keys = {0x20: "space", 0xA0: "space"}
    for number, row in enumerate(letters()):
        kind, text, width, box = row[0], row[1], row[4], row[5]
        if not row[keys_at]:
            continue
        path, wide = drawn(shapes, kind, text, width, box)
        path.simplify(fix_winding=True)
        pen = TTGlyphPen(None)
        path.draw(Cu2QuPen(pen, 0.6, reverse_direction=True))
        name = f"key{number}"
        glyphs[name], widths[name] = pen.glyph(), round(wide)
        for key in row[keys_at]:
            swapped = {0x22: 0x27, 0x27: 0x22}.get(key, key) if "Bishall" in family else key
            keys[swapped] = name
    font = FontBuilder(1000, isTTF=True)
    font.setupGlyphOrder(list(glyphs))
    font.setupCharacterMap(keys)
    font.setupGlyf(glyphs)
    font.setupHorizontalMetrics({name: (widths[name], getattr(font.font["glyf"][name], "xMin", 0)) for name in glyphs})
    font.setupHorizontalHeader(ascent=900, descent=-300)
    said = shapes.font["name"].getDebugName
    bold = style == "Bold"
    font.setupNameTable({
        "familyName": family, "styleName": style, "fullName": f"{family} {style}", "uniqueFontIdentifier": f"{family} {style}",
        "psName": f"{family.replace(' ', '')}-{style}", "version": "Version 1.0", "copyright": said(0),
        "licenseDescription": said(13), "licenseInfoURL": said(14),
        "description": "Letters of Noto Serif Devanagari under the keys of old Nepali fonts.",
    })
    font.setupOS2(sTypoAscender=900, sTypoDescender=-300, usWinAscent=900, usWinDescent=300, sxHeight=HEAD, sCapHeight=HEAD,
                  usWeightClass=700 if bold else 400, fsSelection=0x20 if bold else 0x40)
    font.font["head"].macStyle = int(bold)
    font.font["head"].created = font.font["head"].modified = 3849724800  # so that the same letters make the same file
    font.setupPost()
    font.font.recalcTimestamp = False
    font.save(os.path.join(out, f"{family.replace(' ', '')}-{style}.ttf"))


if __name__ == "__main__":
    for style in ("Regular", "Bold"):
        noto = Shapes(os.path.join(sys.argv[1], f"NotoSerifDevanagari-{style}.ttf"))
        for family, keys_at in FAMILIES:
            make(noto, family, keys_at, style, sys.argv[2])
