#!/usr/bin/env python3
"""fonts_in_pdfs.py NAMES FILE.pdf... : lines for office_fonts.txt, out of PDFs that Word made

A PDF holds the numbers of the fonts it was written with: how tall a line of them is (the font's hhea) and how wide each
letter that was used is. NAMES is a comma list of parts of font names, or "all". Numbers only, no shapes. What the lines
say is told in office_fonts.py.
"""
import collections
import re
import struct
import subprocess
import sys

from pypdf import PdfReader

want = [n.lower() for n in sys.argv[1].split(",")]
found = {}


def style_of(name):
    name = name.split("+")[-1]
    low = name.lower()
    style = "b" * ("bold" in low) + "i" * ("italic" in low or "oblique" in low)
    plain = re.sub(r"(PSMT|PS|MT)?[-,]?(Bold|Italic|Regular|Oblique|Normal)*(MT)?$", "", name)
    return plain, style


def unicode_map(data):
    out = {}
    for body in re.findall(rb"beginbfchar(.*?)endbfchar", data, re.S):
        for a, b in re.findall(rb"<([0-9a-fA-F]+)>\s*<([0-9a-fA-F]+)>", body):
            out[int(a, 16)] = bytes.fromhex(b.decode()).decode("utf-16-be", "replace")
    for body in re.findall(rb"beginbfrange(.*?)endbfrange", data, re.S):
        for a, b, c in re.findall(rb"<([0-9a-fA-F]+)>\s*<([0-9a-fA-F]+)>\s*<([0-9a-fA-F]+)>", body):
            first = bytes.fromhex(c.decode()).decode("utf-16-be", "replace")
            for i in range(min(int(b, 16) - int(a, 16) + 1, 65536)):
                out[int(a, 16) + i] = first[:-1] + chr(min(ord(first[-1]) + i, 0x10FFFF)) if first else ""
    return out


def read(path):
    for page in PdfReader(path).pages:
        fonts = (page.get("/Resources") or {}).get("/Font") or {}
        for font in fonts.get_object().values() if fonts else ():
            ref = getattr(font, "idnum", id(font))
            if ref in seen:
                continue
            seen.add(ref)
            font = font.get_object()
            name = str(font.get("/BaseFont", ""))[1:]
            if "all" not in want and not any(w in name.lower() for w in want):
                continue
            kin = font["/DescendantFonts"][0].get_object() if "/DescendantFonts" in font else font
            program = (kin.get("/FontDescriptor") or {}).get("/FontFile2")
            if program is None:
                continue
            d = program.get_object().get_data()
            at = {d[12 + 16 * i : 16 + 16 * i].decode("latin1"): struct.unpack(">II", d[20 + 16 * i : 28 + 16 * i]) for i in range(struct.unpack(">H", d[4:6])[0])}
            if not {"head", "hhea", "hmtx"} <= set(at):
                continue
            upem = struct.unpack(">H", d[at["head"][0] + 18 : at["head"][0] + 20])[0]
            ascent, descent, gap = struct.unpack(">hhh", d[at["hhea"][0] + 4 : at["hhea"][0] + 10])
            one = found.setdefault(style_of(name), {"upem": upem, "line": collections.Counter(), "w": {}})
            one["line"][(ascent, descent, gap)] += 1
            if kin is font:
                if "/Widths" in font and "/FirstChar" in font:
                    for i, w in enumerate(font["/Widths"].get_object()):
                        code = font["/FirstChar"] + i
                        # Past the letters of ASCII the codes are the PDF's own.
                        if w and code < 127:
                            one["w"][bytes([code]).decode("cp1252", "replace")] = round(float(w))
                continue
            if "/ToUnicode" not in font:
                continue
            wide = {}
            w = kin.get("/W")
            w = list(w.get_object()) if w is not None else []
            while len(w) >= 2:
                second = w[1].get_object() if hasattr(w[1], "get_object") else w[1]
                if isinstance(second, list):
                    wide.update((int(w[0]) + i, float(x)) for i, x in enumerate(second))
                    w = w[2:]
                else:
                    wide.update((i, float(w[2])) for i in range(int(w[0]), min(int(second), int(w[0]) + 65536) + 1))
                    w = w[3:]
            # A range may name letters that the page doesn't have, and name them wrong: only those of its text
            # count, and only where every code for one is as wide.
            told = collections.defaultdict(set)
            for code, text in unicode_map(font["/ToUnicode"].get_object().get_data()).items():
                if len(text) == 1 and wide.get(code) and text in used:
                    told[text].add(round(wide[code]))
            for text, widths in told.items():
                if len(widths) == 1:
                    one["w"].setdefault(text, widths.pop())


for path in sys.argv[2:]:
    seen = set()
    used = set(subprocess.run(["pdftotext", path, "-"], capture_output=True, text=True, errors="replace").stdout)
    try:
        read(path)
    except Exception as e:  # a broken file holds nothing for us
        print(f"# {path}: {type(e).__name__} {e}", file=sys.stderr)
for (name, style), one in sorted(found.items()):
    (ascent, descent, gap), _ = one["line"].most_common(1)[0]
    k = 1000 / one["upem"]
    ascii_ = [one["w"].get(chr(32 + i), 0) for i in range(95)]
    others = sorted((ord(c), w) for c, w in one["w"].items() if not 32 <= ord(c) < 127 and c != "\ufffd")
    print("|".join(map(str, ("W", name.lower(), style, round(ascent * k), round(descent * k), round(gap * k), " ".join(map(str, ascii_)), " ".join(f"{c}:{w}" for c, w in others)))))
