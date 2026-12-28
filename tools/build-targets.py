#!/usr/bin/env python3
"""The ninja targets one job needs, so a change to one component does not build the whole module.

tools/build-targets.py app <build-dir>              the default targets without the programs only tests use
tools/build-targets.py test <build-dir> <filter>    what the tests that `meson test <filter>` picks need

Exit 3: a meson.build is newer than build.ninja; build the target build.ninja, then ask again.
Prints nothing when no test matches: the caller then builds everything.
"""

import fnmatch
import json
import os
import sys
from pathlib import Path


def load(build: Path, name: str):
    return json.loads((build / "meson-info" / f"intro-{name}.json").read_text())


def stale(build: Path) -> bool:
    configured = (build / "build.ninja").stat().st_mtime
    return any(os.stat(f).st_mtime > configured for f in load(build, "buildsystem_files") if os.path.exists(f))


def matches(test: dict, pattern: str) -> bool:
    suite, colon, name = pattern.partition(":")
    if not colon:
        return fnmatch.fnmatch(test["name"], pattern)
    projects = {s.partition(":")[0] for s in test["suite"]}
    return any(fnmatch.fnmatch(p, suite or "*") for p in projects) and fnmatch.fnmatch(test["name"], name or "*")


def outputs(build: Path, targets: list[dict]) -> list[str]:
    return sorted({os.path.relpath(f, build) for t in targets for f in t["filename"]})


def main() -> None:
    job, build = sys.argv[1], Path(sys.argv[2]).resolve()
    if stale(build):
        sys.exit(3)
    targets, tests = load(build, "targets"), load(build, "tests")
    if job == "app":
        used_by_tests = {d for t in tests for d in t["depends"]}
        test_only = {
            t["id"] for t in targets if t["type"] == "executable" and t["id"] in used_by_tests and not t["installed"]
        }
        wanted = [t for t in targets if t["build_by_default"] and t["id"] not in test_only]
    else:
        needed = {d for t in tests if matches(t, sys.argv[3]) for d in t["depends"]}
        wanted = [t for t in targets if t["id"] in needed]
    print("\n".join(outputs(build, wanted)))


main()
