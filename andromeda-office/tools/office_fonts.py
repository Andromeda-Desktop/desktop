#!/usr/bin/env python3
"""office_fonts.py BETTEROFFICE > engine/word-fonts/src/office_fonts.txt

How wide the letters of Office's fonts are and how tall their lines, for computers without those fonts: out of
BetterOffice's tables (Apache-2.0, crates/ooxml-text/src/family_metrics.rs and word_fonts.rs), and for fonts with a free
twin of the same widths out of that twin (packages/fonts/assets, OFL). Numbers only, no shapes.

T|names, with commas|units of an em|ascent|descent|gap|1: East Asian|how much wider than what stands in for it, or 1
A|name|how wide the words of ARABIC in office.rs are in it, in ems|in its bold
B|the same for the bold face, where it is another
W|name|b, i, bi or nothing|ascent|descent|gap, in thousandths of an em|95 widths from the space on|code:width of others
"""
import re
import struct
import sys

root = sys.argv[1]
metrics = open(f"{root}/crates/ooxml-text/src/family_metrics.rs").read()
lines = open(f"{root}/crates/ooxml-text/src/word_fonts.rs").read().split("#[cfg(test)]")[0]
print("# Made by andromeda-office/tools/office_fonts.py; what the lines say is told there.")

consts = {n: (ea, [int(x) for x in re.findall(r"-?\d+", a)]) for n, ea, a in re.findall(r"const (\w+): RequestedLineMetrics = (ea|latin)\(([^)]*)\)", lines)}
for table, letter in (("EAST_ASIAN_FACES", "T"), ("LATIN_FACES", "T"), ("BOLD_FACES", "B")):
    body = lines[lines.index(f"const {table}") :]
    body = re.sub(r"//[^\n]*", "", body[: body.index("\n];")])
    for names, how, args in re.findall(r"&\[((?:\s*\"[^\"]*\",?\s*)+)\],\s*(ea|latin_scaled|latin|[A-Z_0-9]+)(\([^)]*\))?", body):
        names = ",".join(re.findall(r'"([^"]*)"', names))
        scale = "1"
        if args:
            numbers = re.findall(r"-?[\d.]+", args)
            if how == "latin_scaled":
                scale = numbers.pop()
            east, numbers = how == "ea", [int(n) for n in numbers]
        else:
            east, numbers = consts[how][0] == "ea", consts[how][1]
        upem, ascent, descent, gap = (numbers + [0])[:4]
        print("|".join(map(str, (letter, names, upem, ascent, descent, gap, int(east), scale))))

# The names that files made elsewhere carry, with what Word draws instead.
for names, like in (
    ("arial unicode ms,opensymbol,starsymbol", "2048|2189|-555|0|1|1"),
    ("仿宋_gb2312,fangsong_gb2312,楷体_gb2312,kaiti_gb2312,华文中宋,华文仿宋,华文楷体,华文宋体,方正小标宋简体", "256|220|-36|0|1|1"),
):
    print(f"T|{names}|{like}")

seen = set()


def show(family, bold, italic, ascent, descent, gap, widths, others):
    if (family, bold, italic) in seen:
        return
    seen.add((family, bold, italic))
    style = "b" * bold + "i" * italic
    print("|".join(map(str, ("W", family, style, ascent, descent, gap, " ".join(map(str, widths)), " ".join(f"{c}:{w}" for c, w in others)))))


tables = {}
for name, ascent, descent, gap, ascii_, extra in re.findall(
    r"static (\w+): FamilyMetrics = FamilyMetrics \{\s*ascent: (-?\d+),\s*descent: (-?\d+),\s*line_gap: (-?\d+),\s*ascii: \[([^\]]*)\],\s*extra: &\[(.*?)\],\s*\};",
    metrics,
    re.S,
):
    tables[name] = (ascent, descent, gap, re.findall(r"\d+", ascii_), re.findall(r"\((\d+), (\d+)\)", extra))
for family, bold, italic, name in re.findall(r'family: "([^"]+)",\s*bold: (\w+),\s*italic: (\w+),\s*metrics: &(\w+)', metrics):
    if name in tables:
        show(family, bold == "true", italic == "true", *tables[name])

TWINS = {
    "georgia": "Gelasio", "comic sans ms": "ComicRelief", "open sans": "OpenSans", "roboto": "Roboto", "montserrat": "Montserrat",
    "poppins": "Poppins", "oswald": "Oswald", "source sans pro": "SourceSans3", "dm sans": "DMSans", "heebo": "Heebo",
}  # fmt: skip


def face(path):
    d = open(path, "rb").read()
    at = {d[12 + 16 * i : 16 + 16 * i].decode(): struct.unpack(">II", d[20 + 16 * i : 28 + 16 * i]) for i in range(struct.unpack(">H", d[4:6])[0])}
    table = lambda n: d[at[n][0] : at[n][0] + at[n][1]]
    upem = struct.unpack(">H", table("head")[18:20])[0]
    hhea = table("hhea")
    ascent, descent, gap = struct.unpack(">hhh", hhea[4:10])
    count = struct.unpack(">H", hhea[34:36])[0]
    hmtx = table("hmtx")
    width = lambda g: struct.unpack(">H", hmtx[4 * min(g, count - 1) :][:2])[0]
    cmap, glyphs = table("cmap"), {}
    for i in range(struct.unpack(">H", cmap[2:4])[0]):
        sub = cmap[struct.unpack(">I", cmap[8 + 8 * i : 12 + 8 * i])[0] :]
        if struct.unpack(">H", sub[:2])[0] == 4:
            n = struct.unpack(">H", sub[6:8])[0] // 2
            part = lambda k: struct.unpack(f">{n}H", sub[14 + 2 * n * k + (2 if k else 0) :][: 2 * n])
            ends, starts, deltas, offsets = part(0), part(1), part(2), part(3)
            for s in range(n):
                for c in range(starts[s], min(ends[s], 0xFFFE) + 1):
                    if offsets[s]:
                        p = 16 + 6 * n + 2 * s + offsets[s] + 2 * (c - starts[s])
                        g = struct.unpack(">H", sub[p : p + 2])[0]
                        g = (g + deltas[s]) & 0xFFFF if g else 0
                    else:
                        g = (c + deltas[s]) & 0xFFFF
                    if g:
                        glyphs[c] = g
    em = lambda v: round(v * 1000 / upem)
    return em(ascent), em(descent), em(gap), {c: em(width(g)) for c, g in glyphs.items()}


for family, twin in TWINS.items():
    for style, bold, italic in (("Regular", 0, 0), ("Bold", 1, 0), ("Italic", 0, 1), ("BoldItalic", 1, 1)):
        try:
            ascent, descent, gap, w = face(f"{root}/packages/fonts/assets/{twin}-{style}.ttf")
        except FileNotFoundError:
            continue
        others = [(c, w[c]) for c in sorted(w) if 0xA0 <= c < 0x530 or 0x2010 <= c < 0x2050 or 0x20A0 <= c < 0x2130]
        show(family, bool(bold), bool(italic), ascent, descent, gap, [w.get(c, 0) for c in range(32, 127)], [o for o in others if o[1]])
