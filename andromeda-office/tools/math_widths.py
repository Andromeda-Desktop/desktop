#!/usr/bin/env python3
"""math_widths.py WIDTHS.json >> engine/word-fonts/src/office_fonts.txt

How wide the signs of Cambria Math are, from pages that PowerPoint made of slides with formulas: WIDTHS.json says for
each sign how often it was seen at each width, in ems. A sign in an exponent has a wider form of its own, under the name
"cambria math script". Numbers only, no shapes. Upright letters on the line are as wide as
Cambria's.
"""
import json
import sys
import unicodedata

seen = json.load(open(sys.argv[1]))
base, script = {}, {}
for sign, widths in seen.items():
    if len(sign) != 1 or unicodedata.category(sign) in ("Mn", "Cc", "Co", "Cn") or 0x600 <= ord(sign) < 0x2000:
        continue
    total = sum(n for _, n in widths)
    good = sorted(w for w, n in widths if w > 0 and n >= total * 0.04)
    if not good or sign.isascii() and sign not in "()[]{}|/+=<>,.:!~0123456789":
        continue
    most = max(widths, key=lambda w: w[1])[0]
    # The narrowest is the sign on the line, but for a hair: a minus is the narrower one in an exponent.
    base[sign] = most if 0.96 < good[0] / most else good[0]
    other = [w for w in good if w != base[sign] and 0.96 < w / base[sign] < 1.17]
    if other:
        script[sign] = other[0]
for name, table in (("cambria math", base), ("cambria math script", script)):
    ascii_ = " ".join(str(round(table.get(chr(c), 0) * 1000)) for c in range(0x20, 0x7F))
    others = " ".join(f"{ord(c)}:{round(w * 1000)}" for c, w in sorted(table.items()) if not c.isascii())
    print(f"W|{name}||950|-222|0|{ascii_}|{others}")
