#!/usr/bin/env python3
"""Turns a crash or freeze report of a released build into functions, files and lines, from the symbols of its release.
The user sends only the report: the one file of Settings > Problems > Save report (`andromeda debug report`), or a file
of ~/.local/state/andromeda/crashes.
  tools/trace-report.py REPORT...                    downloads the symbols of the report's version with gh
  tools/trace-report.py --symbols TAR REPORT...      uses these symbols (repeatable); downloads nothing
The debug files a report needs stay in ~/.cache/andromeda-symbols, named by build ID, so the next report of that build is
instant. System libraries are traced when DEBUGINFOD_URLS names a server. Needs eu-addr2line (elfutils): GNU addr2line
finds no line in our LTO builds. Exit 1 when no frame of ours was traced."""

import argparse
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

from app_definition import ROOT, Registry
from symbols_elf import Elf, members

REPO = "Andromeda-Desktop/desktop"
CACHE = pathlib.Path(os.environ.get("XDG_CACHE_HOME") or pathlib.Path.home() / ".cache") / "andromeda-symbols"
FRAME = re.compile(r"#(\d+) (?:0x[0-9a-f]+ )?(\S+)\+(0x[0-9a-f]+)(?: (\S+))?$")
OURS = re.compile(r"andromeda|/xdg-desktop-portal-andromeda")
SOURCE = re.compile(r".*?/((?:compositor|shell|apps|andromeda-ui|andromeda-app-kit|andromeda-services|andromeda-term|libdesk[\w-]*|protocol|system|portal|indexer|andromeda-preview)/.*)")


def reports(path):
    """The crash and freeze reports of a file: itself, or each one in the file of `andromeda debug report`."""
    text = pathlib.Path(path).read_text(errors="replace")
    part = re.search(r"^== Crash reports ==\n(.*?)(?=^== |\Z)", text, re.M | re.S)
    if not part:
        return [Report(text)]
    return [Report(one) for one in re.split(r"^--- .*\n", part[1], flags=re.M)[1:]]


class Report:
    def __init__(self, text):
        self.fields, self.frames, self.ids, self.log = {}, [], {}, []
        section = ""
        for line in text.splitlines():
            if section != "log" and re.fullmatch(r"(backtrace|modules|log|kernel_stacks):|user_stack:.*", line):
                section = line.split(":")[0]
            elif section == "log":
                self.log.append(line)
            elif section in ("backtrace", "user_stack"):
                if match := FRAME.match(line):
                    self.frames.append((int(match[1]), match[2], int(match[3], 16), match[4]))
            elif section == "modules":
                module, _, build_id = line.rpartition(" ")
                self.ids[module] = build_id
            elif not section and ": " in line:
                key, value = line.split(": ", 1)
                self.fields[key] = value

    def tags(self):
        """The releases whose symbols may hold this build."""
        version = re.search(r"\d{4}\.\d+\.\d+", self.fields.get("version", ""))
        if not version:
            return []
        units = Registry(ROOT).tag_units("libdesk")
        return [f"{unit}-v{version[0]}" if unit else f"v{version[0]}" for unit in ("", *units)]


def cached(build_id):
    return CACHE / f"{build_id}.debug"


def take(archive, ids, names):
    """Puts the debug files of `ids` into the cache. `names` (module path -> None) gets the ID of a module that the report
    names without one: only Arch's debug files carry the module's name."""
    with tempfile.TemporaryDirectory() as work, tarfile.open(archive) as tar:
        for member in tar:
            package = pathlib.Path(work) / pathlib.Path(member.name).name
            with package.open("wb") as out:
                shutil.copyfileobj(tar.extractfile(member), out)
            for name, data in members(package):
                build_id = Elf(data).build_id
                module = name.removeprefix("usr/lib/debug").removesuffix(".debug")
                if module in names:
                    names[module] = build_id
                elif build_id not in ids:
                    continue
                CACHE.mkdir(parents=True, exist_ok=True)
                part = cached(build_id).with_suffix(".part")
                part.write_bytes(data)
                part.replace(cached(build_id))
            package.unlink()


def download(tag, work):
    """The symbols assets of a release, [] when it has none."""
    done = subprocess.run(["gh", "release", "download", tag, "-R", REPO, "-p", "andromeda-symbols-*", "-D", work],
                          capture_output=True, text=True, check=False)
    return sorted(pathlib.Path(work).glob("andromeda-symbols-*")) if done.returncode == 0 else []


def system_debug(build_id):
    if not build_id or not os.environ.get("DEBUGINFOD_URLS") or not shutil.which("debuginfod-find"):
        return None
    found = subprocess.run(["debuginfod-find", "debuginfo", build_id], capture_output=True, text=True, check=False)
    return found.stdout.strip() or None


def lines(debug, address):
    """[(function, source)], the innermost inlined function first."""
    out = subprocess.run(["eu-addr2line", "-Cfie", debug, hex(address)], capture_output=True, text=True, check=True)
    text = out.stdout.splitlines()
    named = []
    for function, source in zip(text[::2], text[1::2]):
        match = SOURCE.match(source)
        named.append((function.removesuffix(" inlined"), match[1] if match else source))
    return named


def trace(report, archives):
    wanted = {module: report.ids.get(module) for _, module, _, _ in report.frames if OURS.search(module)}
    names = {module: None for module, build_id in wanted.items() if not build_id}

    def missing():
        return {i for i in wanted.values() if i and not cached(i).is_file()}, [m for m in names if not names[m]]

    for archive in archives:
        take(archive, missing()[0], names)
    if not archives:
        for tag in report.tags():
            if not any(missing()):
                break
            with tempfile.TemporaryDirectory() as work:
                for archive in download(tag, work):
                    print(f"symbols: {archive.name}", file=sys.stderr)
                    take(archive, missing()[0], names)
    traced = 0
    for key in ("component", "version", "signal", "time", "message"):
        if key in report.fields:
            print(f"{key}: {report.fields[key]}")
    for index, module, offset, name in report.frames:
        build_id = wanted.get(module) or names.get(module)
        debug = cached(build_id) if build_id and cached(build_id).is_file() else None
        if module not in wanted:
            debug = system_debug(report.ids.get(module))
        # Frames below the first hold return addresses: the call is the byte before.
        found = lines(debug, offset - (index > 0)) if debug else []
        if not found or found[0][0] == "??":
            print(f"#{index} {name or '?'} in {module}+{offset:#x}")
            continue
        traced += module in wanted
        for depth, (function, source) in enumerate(found):
            print(f"{f'#{index}' if depth == 0 else '   by'} {function} at {source}")
    left, unnamed = missing()
    if any(names.values()):
        print("the report has no build ID: these lines are right only if it comes from the Arch packages", file=sys.stderr)
    for build_id in left:
        print(f"no symbols for build {build_id}: {next(m for m, i in wanted.items() if i == build_id)}", file=sys.stderr)
    for module in unnamed:
        print(f"no symbols for {module}: the report has no build ID for it", file=sys.stderr)
    if report.log:
        print("log:\n" + "\n".join(report.log[-20:]))
    return traced > 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--symbols", action="append", default=[], metavar="TAR")
    parser.add_argument("reports", nargs="+", metavar="REPORT")
    options = parser.parse_args()
    if not shutil.which("eu-addr2line"):
        sys.exit("eu-addr2line is missing: install elfutils")
    good = True
    for path in options.reports:
        for report in reports(path):
            good = trace(report, options.symbols) and good
            print()
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
