"""Check Player's actual arm64 load graph in scratch space, not a distribution bundle."""

import argparse
from pathlib import Path
import plistlib
import re
import runpy
import shutil
import subprocess
import sys
import tempfile

TOOLS = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(TOOLS))
stage = runpy.run_path(str(TOOLS / "stage-macos.py"))
target = stage["definition"]("player")[0]["candidates"]["macos-arm64"]
require, loads = stage["require"], stage["loads"]
prefix = Path.home() / ".cache/andromeda-mac/deps"


def exports(library):
    source = (TOOLS.parent / "apps/player/src/mpv_lib.cpp").read_text()
    required = set(re.findall(r'resolve\(handle,\s*"(mpv_\w+)"', source))
    symbols = subprocess.check_output(["llvm-nm", "-gU", library], text=True)
    missing = required - set(re.findall(r"\s_(mpv_\w+)$", symbols, re.M))
    require(required and not missing, f"check Player's libmpv symbols: {sorted(missing)}")
    print(f"{len(required)} libmpv exports verified")


def check(launcher, window_helper=None, screenshot=None):
    with tempfile.TemporaryDirectory() as directory:
        app = Path(directory) / "Player audit.app"
        binary = app / "Contents/MacOS/andromeda-player"
        fw = app / "Contents/Frameworks"
        binary.parent.mkdir(parents=True)
        fw.mkdir()
        shutil.copy(launcher, binary)
        lazy = fw / target["lazy"]
        shutil.copyfile(prefix / "lib" / lazy.name, lazy)
        subprocess.run(["llvm-install-name-tool", "-id", "@rpath/" + lazy.name, lazy], check=True)
        subprocess.run([TOOLS / "macos/bundle-libdesk.sh", app, "", binary, lazy], check=True)
        direct = loads(binary, True)
        graph = {p.name: loads(p, False) for p in sorted(fw.iterdir())}
        print("Player direct:", *direct, flush=True)
        stage["verify_load_graph"](direct, graph, target)
        for name, children in graph.items():
            print(name, *children)
        exports(lazy)
        print(f"{len(graph)} private libraries.")
        if screenshot is not None:
            res = app / "Contents/Resources"
            shutil.copytree(stage["TOOLKIT_ASSETS"], res / "assets", ignore=stage["TOOLKIT_IGNORE"])
            (res / "translations/player").mkdir(parents=True)
            shutil.copyfile(TOOLS.parent / "apps/player/translations/en.json", res / "translations/player/en.json")
            app_def, documents = stage["definition"]("player")
            (app / "Contents/Info.plist").write_bytes(plistlib.dumps(stage["metadata"](app_def, documents, target, "0")))
            runpy.run_path(str(Path(__file__).with_name("smoke-window.py")))["capture"](binary, window_helper, screenshot)

        return sorted(graph)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=Path)
    parser.add_argument("--player-window", nargs=2, type=Path, metavar=("HELPER", "PNG"))
    args = parser.parse_args()
    check(args.launcher, *(args.player_window or (None, None)))
