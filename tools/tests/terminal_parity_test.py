#!/usr/bin/env python3
"""Replay Terminal parity using the published .app and its matching source tag.

Usage: tools/tests/terminal_parity_test.py '/path/Andromeda Terminal.app' /path/to/matching/source
Reuse the supplied binaries and generated files. Restage assets, integrations,
fonts.conf, themes and translations from source using the private bundle asset filter.
"""

import argparse
from pathlib import Path
import plistlib
import runpy
import shutil
import subprocess
import sys
import tempfile
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
recipe = runpy.run_path(str(TOOLS / "stage-macos.py"))
checker = TOOLS / "macos/terminal-parity.py"
parity = runpy.run_path(str(checker))


def reject(control, app, name, mutation):
    path = app / name
    mutation(path)
    try:
        parity["compare"](control, app)
    except ValueError as error:
        if name not in str(error):
            raise
        print(f"Rejected: {name}")
    else:
        raise AssertionError(f"missed drift: {name}")


def replay(original, source, app):
    control = parity["reference"](original)
    res = app / "Contents/Resources"

    def skip(path, _):
        if Path(path) == original / "Contents/Resources":
            return {"assets", "shell-integration", "themes", "translations"}
        return set()

    def add_association(path):
        info = plistlib.loads(path.read_bytes())
        info["CFBundleDocumentTypes"] = [{"LSItemContentTypes": ["public.text"]}]
        path.write_bytes(plistlib.dumps(info))

    shutil.copytree(original, app, symlinks=True, ignore=skip)
    shutil.copytree(source / "andromeda-ui/assets", res / "assets", ignore=recipe["TOOLKIT_IGNORE"])
    shutil.copytree(source / "andromeda-term/data/shell-integration", res / "shell-integration")
    shutil.copytree(source / "apps/terminal/themes", res / "themes")
    shutil.copy2(source / "tools/macos/fonts.conf", res / "fonts/fonts.conf")
    (res / "translations/terminal").mkdir(parents=True)
    shutil.copy(source / "apps/terminal/translations/en.json", res / "translations/terminal/en.json")
    subprocess.run([sys.executable, checker, original, app], check=True)
    for directory in ("Contents/MacOS", "."):
        reject(control, app, directory, lambda path: path.chmod(0o700))
        shutil.copymode(original / directory, app / directory)
    reject(control, app, "Contents/extra-empty", Path.mkdir)
    (app / "Contents/extra-empty").rmdir()
    with patch("os.scandir", side_effect=PermissionError("scan denied")):
        try:
            parity["inventory"](app)
        except PermissionError:
            print("Rejected: unreadable directory")
        else:
            raise AssertionError("accepted an incomplete inventory")
    for name, change in [
        ("Contents/MacOS/andromeda-terminal", lambda path: path.write_bytes(b"changed binary")),
        ("Contents/MacOS/andromeda-app-updater", Path.unlink),
        ("Contents/MacOS/andromeda-ptyd", lambda path: path.chmod(0o644)),
        ("Contents/Info.plist", add_association),
        ("Contents/Resources/translations/terminal/en.json", lambda path: path.write_text("{}")),
        ("Contents/Resources/shell-integration/zsh/.zshenv", Path.unlink),
        ("Contents/Resources/fonts/fonts.conf", Path.unlink),
        ("Contents/Resources/assets/extra", lambda path: path.touch()),
    ]:
        reject(control, app, name, change)
        if (original / name).exists():
            shutil.copy2(original / name, app / name)
        else:
            (app / name).unlink()
    alias = parity["ALIAS"]
    (app / alias).unlink()
    reject(control, app, alias, lambda path: path.symlink_to("../../fonts/fonts.conf"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("source", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        replay(args.reference, args.source, Path(tmp) / "Andromeda Terminal.app")
