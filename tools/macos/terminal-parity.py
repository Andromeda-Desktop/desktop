#!/usr/bin/env python3
"""Compare two Terminal.app stages from identical inputs, before any new signing step.

Pass the current builder's bundle first. Compare bytes, modes and the terminfo
alias, not timestamps. This does not verify signatures or replace native smoke.
"""

import argparse
from collections import Counter
import hashlib
import os
from pathlib import Path
import plistlib
import stat
import struct
import sys

BINARIES = {"andromeda-terminal", "andromeda-ptyd", "andromeda-agentd", "andromeda-app-updater"}
ALIAS = "Contents/Resources/terminfo/61/andromeda"
TERMINFO = "Contents/Resources/terminfo/78/xterm-andromeda"


def inventory(app):
    if app.is_symlink() or app.name != "Andromeda Terminal.app" or not app.is_dir():
        raise ValueError(f"expected a staged Andromeda Terminal.app: {app}")
    files = {}
    pending = [app]
    while pending:
        path = pending.pop()
        name = path.relative_to(app).as_posix()
        mode = path.lstat().st_mode
        if stat.S_ISDIR(mode):
            files[name] = ("dir", stat.S_IMODE(mode))
            with os.scandir(path) as entries:
                pending.extend(path / entry.name for entry in entries)
            continue
        if stat.S_ISLNK(mode):
            target = os.readlink(path)
            if name != ALIAS or os.path.normpath(os.path.join(os.path.dirname(name), target)) != TERMINFO:
                raise ValueError(f"unexpected alias: {name} -> {target}")
            files[name] = ("link", target)
            continue
        if not stat.S_ISREG(mode):
            raise ValueError(f"unexpected file type: {name}")
        with path.open("rb") as handle:
            files[name] = ("file", stat.S_IMODE(mode), hashlib.file_digest(handle, "sha256").hexdigest())
    return files


def reference(app):
    files = inventory(app)
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    if (info.get("CFBundleIdentifier") != "org.andromeda.Terminal"
            or info.get("CFBundleExecutable") != "andromeda-terminal"
            or info.get("LSMinimumSystemVersion") != "26.0"):
        raise ValueError("unexpected Terminal identity or minimum OS")
    binaries = {p.removeprefix("Contents/MacOS/") for p in files if p.startswith("Contents/MacOS/")}
    if binaries != BINARIES:
        raise ValueError(f"unexpected Terminal helper set: {sorted(binaries ^ BINARIES)}")
    for binary in binaries:
        path = app / "Contents/MacOS" / binary
        with path.open("rb") as handle:
            magic, cpu, _, kind = struct.unpack("<4I", handle.read(16))
        if (magic, cpu, kind) != (0xFEEDFACF, 0x100000C, 2) or not path.stat().st_mode & stat.S_IXUSR:
            raise ValueError(f"not an executable arm64 Mach-O: {binary}")
    for pattern in ("Frameworks/*.dylib", "Resources/assets/fonts/*.ttf", "Resources/fonts/fonts.conf",
                    "Resources/fonts/conf.d/*.conf", "Resources/shell-integration/**/*", "Resources/themes/**/*",
                    "Resources/translations/terminal/en.json", "Resources/AppIcon.icns", "Resources/licenses/angle/LICENSE"):
        if not any(item.is_file() for item in (app / "Contents").glob(pattern)):
            raise ValueError(f"missing Terminal input: {pattern}")
    if files.get(TERMINFO, (None,))[0] != "file" or files.get(ALIAS, (None,))[0] != "link":
        raise ValueError("missing Terminal terminfo entry or alias")
    return files


def compare(expected, candidate):
    actual = inventory(candidate)
    changes = [name for name in sorted(expected.keys() | actual.keys()) if expected.get(name) != actual.get(name)]
    if changes:
        raise ValueError("Terminal package drift:\n" + "\n".join(changes))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("control", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    try:
        if args.control.samefile(args.candidate):
            raise ValueError("use two separate stages")
        expected = reference(args.control)
        compare(expected, args.candidate)
        counts = Counter(value[0] for value in expected.values())
        print(f"Terminal parity: {counts['file']} files ({len(BINARIES)} executables), "
              f"{counts['link']} symlink, {counts['dir']} directories including bundle root")
    except (OSError, ValueError, RuntimeError, struct.error, plistlib.InvalidFileException) as error:
        sys.exit(f"terminal-parity: {error}")
