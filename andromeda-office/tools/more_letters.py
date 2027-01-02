#!/usr/bin/env python3
"""more_letters.py HARVEST engine/word-fonts/src/office_fonts.txt : the same table with more letters in it

HARVEST is what fonts_in_pdfs.py found in PDFs that Word made. Fonts that the table has get the widths of the letters it
lacks, but for those that office.rs knows from another (a letter with a mark, or one drawn like a Latin one). Fonts that
the table lacks are left out. Numbers only, no shapes.
"""
import re
import sys
import unicodedata

key = lambda name: re.sub(r"[^a-z0-9]", "", name.lower())
found = {}
for line in open(sys.argv[1]):
    part = line.rstrip("\n").split("|")
    if part[0] == "W":
        widths = {32 + i: int(w) for i, w in enumerate(part[6].split()) if int(w)}
        widths.update((int(c), int(w)) for c, w in (o.split(":") for o in part[7].split()))
        found[key(part[1]), part[2]] = widths

LIKE = dict(zip("АВЕМНОРСТХІЈЅаеорсухіјѕёѐЁЀїЇ", "ABEMHOPCTXIJSaeopcyxijseeEEiI"))
LIKE.update(zip("ΑΒΕΖΗΙΚΜΝΟΡΤΥΧο", "ABEZHIKMNOPTYXo"))
LIKE.update({"đ": "d", "ł": "l", "Ł": "L", "ħ": "h", "Ħ": "H", "ı": "i", "Đ": "D"})
BESIDE = "ďľĽťŉĿŀ"


def like(c):
    if c in LIKE:
        return LIKE[c]
    parts = unicodedata.normalize("NFD", c)
    return parts[0] if c not in BESIDE and len(parts) > 1 and parts[0].isascii() and "\u031b" not in parts else None


for line in open(sys.argv[2]):
    line = line.rstrip("\n")
    part = line.split("|")
    if part[0] != "W":
        print(line)
        continue
    ascii_ = [int(w) for w in part[6].split()]
    others = {int(c): int(w) for c, w in (o.split(":") for o in (part[7] if len(part) > 7 else "").split())}
    # A table of a few fixed widths (the typewriter-like fonts of East Asia) stays as it is.
    seen = found.get((key(part[1]), part[2]), {}) if sum(w > 0 for w in ascii_) >= 45 else {}
    derived = {c: ascii_[ord(like(chr(c))) - 32] for c in seen if c > 126 and like(chr(c))}
    off = [c for c, w in derived.items() if abs(seen[c] - w) > 1]
    # Where letters drawn alike are not as wide, the PDF names its letters wrong.
    if len(off) < 2 and len(off) * 3 <= len(derived):
        for c, w in seen.items():
            if c > 126 and abs(derived.get(c, 0) - w) > 1:
                others.setdefault(c, w)
    else:
        print("left out:", part[1], part[2], file=sys.stderr)
    part[7:] = [" ".join(f"{c}:{w}" for c, w in sorted(others.items()))]
    print("|".join(part))
