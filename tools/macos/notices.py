#!/usr/bin/env python3
"""Adds the licence texts of a bundle to CONTENTS/Resources/licenses: Andromeda's own, those of the code in andromeda-ui, and
the notice that deps.py recorded for each library in CONTENTS/Frameworks. A library without one is named and left out,
except libghostty-vt, whose text the caller adds.
Usage: notices.py CONTENTS [PREFIX]"""
import json
import os
from pathlib import Path
import shutil
import sys

ROOT = Path(__file__).resolve().parents[2]
TEXTS = {"LICENSE": "LICENSE", "NOTICE": "NOTICE", "CREDITS.md": "CREDITS.md",
         "header-only.txt": "licenses/header-only.txt", "nanolight.txt": "licenses/nanolight.txt",
         "galaxy-renderer.txt": "licenses/galaxy-renderer.txt", "unicode.txt": "licenses/unicode.txt",
         "fzy.txt": "andromeda-ui/third_party/fzy/LICENSE", "wuffs.txt": "andromeda-ui/third_party/wuffs/LICENSE-MIT"}

contents = Path(sys.argv[1])
prefix = Path(sys.argv[2] if len(sys.argv) > 2 else os.path.expanduser("~/.cache/andromeda-mac/deps"))
notices = prefix / "share/licenses"
out = contents / "Resources/licenses"
out.mkdir(parents=True, exist_ok=True)
for name, source in TEXTS.items():
    shutil.copyfile(ROOT / source, out / name)
inventory = json.loads((notices / "Inventory.json").read_text())
for library in sorted(path.name for path in (contents / "Frameworks").iterdir()):
    if library in inventory:
        notice = notices / inventory[library]["notice"]
        if notice.exists():
            shutil.copyfile(notice, out / (library + ".txt"))
            continue
    if not library.startswith("libghostty-vt"):
        print(f"notices.py: no licence text for {library}", file=sys.stderr)
