#!/usr/bin/env python3
"""Checks that every program and library in the release packages of DIR has its debug file in the symbols TAR of
tools/symbols-pack.sh: same build ID, with functions and lines. Without that, a crash report from the release can never
be traced to a line (tools/trace-report.py).
  tools/symbols-check.py TAR DIR        DIR holds *.pkg.tar.zst or *.deb
  tools/symbols-check.py --no-programs DIR
Exit 1 lists every file that lacks one, or with --no-programs, each program or library in DIR. A package that is not built here (Link, xwayland-satellite) is left out."""

import pathlib
import shutil
import sys
import tarfile

from symbols_elf import Elf, members

NOT_OURS = ("andromeda-link", "droiduin", "xwayland-satellite")


def main():
    archive, directory = sys.argv[1], pathlib.Path(sys.argv[2])
    packages = [p for p in sorted([*directory.glob("*.pkg.tar.zst"), *directory.glob("*.deb")])
                if not p.name.startswith(NOT_OURS) and "-dbgsym_" not in p.name and "-debug-" not in p.name]
    if archive == "--no-programs":
        programs = [f"{package.name}: {name}" for package in packages for name, _ in members(package)]
        print("\n".join(programs) or f"symbols: {len(packages)} packages without a program: no debug files to keep")
        return 1 if programs or not packages else 0
    debug = {}
    work = pathlib.Path(archive).with_suffix(".check")
    work.mkdir()
    try:
        with tarfile.open(archive) as tar:
            for member in tar:
                path = work / member.name
                with path.open("wb") as out:
                    shutil.copyfileobj(tar.extractfile(member), out)
                for name, data in members(path):
                    elf = Elf(data)
                    debug[elf.build_id] = (name, elf.sections)
                path.unlink()
    finally:
        for left in work.iterdir():
            left.unlink()
        work.rmdir()
    count, problems = 0, []
    for package in packages:
        for name, data in members(package):
            count += 1
            build_id = Elf(data).build_id
            found = debug.get(build_id) if build_id else None
            if not build_id:
                problems.append(f"{package.name}: {name} has no build ID")
            elif not found:
                problems.append(f"{package.name}: {name} has no debug file (build ID {build_id})")
            elif not {".debug_info", ".debug_line"} <= found[1]:
                problems.append(f"{package.name}: {name}: its debug file has no functions or lines")
    if not packages or not count:
        problems.append(f"{directory} has no package with a program")
    for problem in problems:
        print(f"::error::symbols: {problem}", file=sys.stderr)
    if problems:
        return 1
    print(f"symbols: {count} programs and libraries in {len(packages)} packages match {pathlib.Path(archive).name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
