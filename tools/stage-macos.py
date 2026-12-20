"""Stage an unsigned arm64 Player candidate from a prebuilt launcher and a library inventory (deps.py --media)."""

import argparse
import configparser
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

from app_definition import APPS, definition, require

TOOLS = Path(__file__).resolve().parent
TOOLKIT_ASSETS = TOOLS.parent / "libdesk-ui/assets"
TOOLKIT_IGNORE = shutil.ignore_patterns("*-wallpaper.png")
UTI = {"audio/mpeg": "public.mp3", "video/mp4": "public.mpeg-4"}


def command(*args, **kwargs):
    return subprocess.check_output(args, text=True, **kwargs)


def metadata(app, documents, target, version):
    require(re.fullmatch(r"\d+(?:\.\d+){0,2}", version), "invalid bundle version")
    types = [UTI[mime] for mime in documents if mime in UTI]
    require(types, "no mapped document types")
    return {
        "CFBundleIdentifier": app["id"], "CFBundleExecutable": app["executable"],
        "CFBundleName": "Andromeda Player", "CFBundleIconFile": "AppIcon",
        "CFBundlePackageType": "APPL", "CFBundleVersion": version, "CFBundleShortVersionString": version,
        "LSMinimumSystemVersion": target["minimum"], "NSHighResolutionCapable": True,
        "NSPrincipalClass": "NSApplication",
        "CFBundleDocumentTypes": [{"CFBundleTypeRole": "Viewer", "LSHandlerRank": "Alternate",
                                   "LSItemContentTypes": types}],
    }


def checked(path, root):
    require(path.resolve(strict=True).is_relative_to(root) and path.is_file() and path.stat().st_size,
            f"missing, empty or external input: {path}")
    return path


def prepare(prefix, inventory, private):
    (private / "lib").mkdir(parents=True)
    for name, spec in inventory.items():
        require(re.fullmatch(r"lib[\w.+-]+\.dylib", name) and spec["source"].strip(), f"invalid input: {name}")
        lib = checked(prefix / "lib" / name, prefix)
        copy = private / "lib" / name
        shutil.copyfile(lib, copy)
        with copy.open("rb") as stream:
            require(hashlib.file_digest(stream, "sha256").hexdigest() == spec["sha256"], f"hash mismatch: {name}")
    for item in ("fontconfig/conf.avail", "licenses/angle"):
        source = (prefix / "share" / item).resolve(strict=True)
        require(source.is_relative_to(prefix), f"external resource directory: {item}")
        destination = private / "share" / item
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.symlink_to(source)


def permitted(licence):
    """An SPDX expression the bundle may ship: one way to satisfy it names no GPL or AGPL (LGPL is fine). AND binds
    tighter than OR; a malformed expression is not permitted."""
    tokens = re.findall(r"\(|\)|[^\s()]+", licence)
    at = 0

    def peek():
        return tokens[at] if at < len(tokens) else None

    def take():
        nonlocal at
        at += 1
        return tokens[at - 1]

    def term():
        if peek() == "(":
            take()
            value = either()
            if take() != ")":
                raise ValueError(licence)
            return value
        name = take()
        if name in (None, ")", "AND", "OR", "WITH", "NOASSERTION", "NONE"):
            raise ValueError(licence)
        if peek() == "WITH":
            take()
            take()
        return not re.search(r"(?<!L)GPL", name)

    def both():
        value = term()
        while peek() == "AND":
            take()
            value = term() and value
        return value

    def either():
        value = both()
        while peek() == "OR":
            take()
            value = both() or value
        return value

    try:
        value = either()
        return value and at == len(tokens)
    except (ValueError, IndexError, TypeError):
        return False


def receipt(prefix, inventory, fw, licenses):
    """The inventory entries of the libraries in FW, with their notices copied to LICENSES."""
    lock = {}
    notices = prefix / "share/licenses"
    licenses.mkdir(parents=True, exist_ok=True)
    for name in sorted(item.name for item in fw.iterdir()):
        require(name in inventory, f"unresolved library: {name}")
        spec = inventory[name]
        require(permitted(spec["licence"]), f"licence not permitted in the bundle: {name} ({spec['licence']})")
        shutil.copyfile(checked(notices / spec["notice"], notices), licenses / (name + ".txt"))
        lock[name] = spec
    (licenses / "Inputs.json").write_text(json.dumps(lock, indent=2) + "\n")
    return lock


def loads(path, executable):
    with path.open("rb") as stream:
        magic, cpu, _, kind = struct.unpack("<4I", stream.read(16))
    require((magic, cpu, kind) == (0xFEEDFACF, 0x100000C, 2 if executable else 6), f"not a thin arm64 image: {path}")
    output = command("llvm-otool", "-l", path)
    names, search, ids = [], [], []
    for block in output.split("Load command ")[1:]:
        cmd = re.search(r"\bcmd (LC_\w+)", block).group(1)
        if cmd == "LC_RPATH":
            search.append(re.search(r"\bpath (.+?) \(offset", block).group(1))
        elif cmd.endswith("_DYLIB"):
            name = re.search(r"\bname (.+?) \(offset", block).group(1)
            if cmd == "LC_ID_DYLIB":
                ids.append(name)
            elif name.startswith(("/usr/lib/", "/System/Library/")) and ".." not in Path(name).parts:
                continue
            else:
                require(name == "@rpath/" + Path(name).name, f"external dependency: {name}")
                names.append(Path(name).name)
    required = "@executable_path/../Frameworks" if executable else "@loader_path"
    require(search == [required], f"wrong search path: {path}")
    require(ids == ([] if executable else ["@rpath/" + path.name]), f"wrong library identity: {path}")
    return names


def verify_load_graph(direct, graph, target):
    """Verify both launch-time reachability and the separate on-demand mpv closure."""
    lazy = target["lazy"]

    def closure(roots):
        pending, seen = list(roots), set()
        while pending:
            name = pending.pop()
            if name in seen:
                continue
            require(name in graph, f"unresolved library: {name}")
            seen.add(name)
            children = graph[name]
            require(lazy not in children, "mpv must load on demand")
            pending.extend(children)
        return seen

    def has_library(stem, names):
        return any(re.fullmatch(re.escape(stem) + r"(?:\.\d+)*\.dylib", name) for name in names)

    require(lazy not in direct, "mpv must load on demand")
    require(has_library("libavformat", direct), "missing direct dependency: libavformat")
    eager = closure(direct)
    # The linker need not emit a separate load command for libavutil when a
    # launch-time library already loads it. It must not depend on opening mpv.
    for stem in target["linked"]:
        require(has_library(stem, eager), f"missing launch-time dependency: {stem}")
    require(eager | closure([lazy]) == set(graph), "unused library in bundle")


def verify(contents, info, target, lock, helpers=()):
    macos, fw, resources = (contents / name for name in ("MacOS", "Frameworks", "Resources"))
    require({p.name for p in contents.iterdir()} == {"MacOS", "Frameworks", "Resources", "Info.plist"},
            "unexpected bundle content")
    for item in contents.rglob("*"):
        require(not item.is_symlink(), f"unexpected symlink: {item}")
    exe = macos / info["CFBundleExecutable"]
    executables = {exe.name, *helpers}
    require({item.name for item in macos.iterdir()} == executables
            and all(os.access(macos / name, os.X_OK) for name in executables), "missing or extra executable")
    require(plistlib.loads((contents / "Info.plist").read_bytes()) == info, "application metadata mismatch")
    require({item.name for item in fw.iterdir()} == set(lock), "library inventory mismatch")
    for name in lock:
        checked(resources / "licenses" / (name + ".txt"), resources)
    verify_load_graph(loads(exe, True), {name: loads(fw / name, False) for name in lock}, target)
    for asset in ("AppIcon.icns", "translations/player/en.json", "fonts/fonts.conf", "licenses/angle/LICENSE"):
        checked(resources / asset, resources)
    for source in TOOLKIT_ASSETS.rglob("*"):
        if source.is_file() and source.name not in TOOLKIT_IGNORE(str(source.parent), [source.name]):
            relative = source.relative_to(TOOLKIT_ASSETS)
            staged = resources / "assets" / relative
            require(staged.is_file(), f"missing toolkit asset: {relative}")
            checked(staged, resources)
            require(staged.stat().st_size == source.stat().st_size, f"wrong toolkit asset: {relative}")
    require(json.loads((resources / "licenses/Inputs.json").read_text()) == lock, "wrong library receipt")
    require((resources / "translations/player/en.json").read_bytes() ==
            (APPS / "player/translations/en.json").read_bytes(), "wrong Player catalog")


def stage(args):
    app, documents = definition("player")
    target = app["candidates"]["macos-arm64"]
    require(target["minimum"] == "26.0" and app["components"] == ["mpv"] and target["lazy"] == "libmpv.2.dylib"
            and target["linked"] == ["libavformat", "libavutil"], "unsupported media components")
    version = command(TOOLS / "unit-version.sh", "player").strip().split(".r")[0]
    info = metadata(app, documents, target, version)
    inventory = json.loads(args.inventory.read_text())
    require(target["lazy"] in inventory and len({name.casefold() for name in inventory}) == len(inventory),
            "missing mpv or ambiguous libraries")
    output = args.output.resolve() / (info["CFBundleName"] + ".app")
    require(not os.path.lexists(output), f"refusing to overwrite {output}")
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        home = Path(tmp)
        contents = home / output.name / "Contents"
        fw, res = contents / "Frameworks", contents / "Resources"
        binary = contents / "MacOS" / app["executable"]
        private = home / ".cache/andromeda-mac/deps"
        prefix = args.prefix.resolve(strict=True)
        prepare(prefix, inventory, private)
        binary.parent.mkdir(parents=True)
        fw.mkdir()
        shutil.copy(args.launcher, binary)
        binary.chmod(0o755)
        for helper in args.helper:
            shutil.copy(helper, binary.parent / helper.name)
            (binary.parent / helper.name).chmod(0o755)
        lazy = fw / target["lazy"]
        shutil.copyfile(private / "lib" / lazy.name, lazy)
        command("llvm-install-name-tool", "-id", "@rpath/" + lazy.name, lazy)
        command(TOOLS / "macos/bundle-libdesk.sh", contents.parent, "", binary, lazy, env={**os.environ, "HOME": tmp})
        lock = receipt(prefix, inventory, fw, res / "licenses")
        shutil.copytree(TOOLKIT_ASSETS, res / "assets", ignore=TOOLKIT_IGNORE)
        (res / "translations/player").mkdir(parents=True)
        shutil.copyfile(APPS / "player/translations/en.json", res / "translations/player/en.json")
        command(TOOLS / "macos/icns.py", APPS / "player/data/icons" / (app["id"] + ".svg"), res / "AppIcon.icns")
        (contents / "Info.plist").write_bytes(plistlib.dumps(info))
        verify(contents, info, target, lock, [helper.name for helper in args.helper])
        contents.parent.rename(output)
    print(f"Unsigned staging candidate: {output}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("launcher", "prefix", "inventory", "output"):
        parser.add_argument(argument, type=Path)
    parser.add_argument("--helper", type=Path, action="append", default=[], help="another executable for Contents/MacOS")
    try:
        stage(parser.parse_args())
    except (ValueError, OSError, KeyError, AttributeError, TypeError, configparser.Error, struct.error,
            subprocess.CalledProcessError) as error:
        sys.exit(f"stage-macos: {error}")
