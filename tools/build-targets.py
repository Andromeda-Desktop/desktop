#!/usr/bin/env python3
"""The ninja targets one job needs, so a change to one component does not build the whole module.

tools/build-targets.py app <build-dir> [--module <name>]                  default targets without programs only tests use
tools/build-targets.py test <build-dir> [--module <name>] [filter]        what the tests picked by module/filter need
tools/build-targets.py stamp <build-dir> --module <name> [--kind b|test]  output files and mtimes for one module
tools/build-targets.py suites <module>                                    meson test suites owned by one module
tools/build-targets.py suite-args <build-dir> <module>                    --suite/--no-suite args for meson test
test and suite-args take --suites "<suite> ..." in place of the module's own suites.

Exit 3: a meson.build is newer than build.ninja; build the target build.ninja, then ask again.
Prints nothing when no test matches: the caller decides whether to skip or fall back.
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


MODULE_SUITES = {
    "shell": ("shell", "andromeda-services"),
    "markup": ("markup", "libdesk-markup"),
}


def module_suites(module: str) -> tuple[str, ...]:
    return MODULE_SUITES.get(module, (module,))


def test_in_suites(test: dict, suites: tuple[str, ...]) -> bool:
    wanted = set(suites)
    return any(s.partition(":")[0] in wanted for s in test["suite"])


def test_in_module(test: dict, module: str) -> bool:
    return test_in_suites(test, module_suites(module))


def matches(test: dict, pattern: str) -> bool:
    if not pattern:
        return True
    suite, colon, name = pattern.partition(":")
    if not colon:
        return fnmatch.fnmatch(test["name"], pattern)
    projects = {s.partition(":")[0] for s in test["suite"]}
    return any(fnmatch.fnmatch(p, suite or "*") for p in projects) and fnmatch.fnmatch(test["name"], name or "*")


def app_targets(targets: list[dict], tests: list[dict], module: str | None) -> list[dict]:
    eligible = targets if module is None else [t for t in targets if t.get("subproject") == module]
    used_by_tests = {d for t in tests for d in t["depends"]}
    test_only = {
        t["id"] for t in eligible if t["type"] == "executable" and t["id"] in used_by_tests and not t["installed"]
    }
    return [t for t in eligible if t["build_by_default"] and t["id"] not in test_only]


def outputs(build: Path, targets: list[dict]) -> list[str]:
    return sorted({os.path.relpath(f, build) for t in targets for f in t["filename"]})


def print_stamp(build: Path, targets: list[dict], tests: list[dict], module: str, kind: str) -> None:
    by_id = {t["id"]: t for t in targets}
    if kind == "build":
        todo = [t["id"] for t in app_targets(targets, tests, module)]
    else:
        todo = [t["id"] for t in targets if t.get("subproject") == module]
        todo += [d for t in tests if test_in_module(t, module) for d in t["depends"]]
    seen, files = set(), set()
    while todo:
        tid = todo.pop()
        if tid in seen or tid not in by_id:
            continue
        seen.add(tid)
        t = by_id[tid]
        files.update(t["filename"])
        todo.extend(t["depends"])
    for f in sorted(files):
        try:
            st = os.stat(f)
        except FileNotFoundError:
            continue
        print(f"{os.path.relpath(f, build)} {st.st_mtime_ns}")


def parse_args(argv: list[str]) -> tuple[list[str], str | None, str, tuple[str, ...]]:
    pos: list[str] = []
    module: str | None = None
    kind = "test"
    suites: tuple[str, ...] = ()
    i = 0
    while i < len(argv):
        if argv[i] == "--module" and i + 1 < len(argv):
            module = argv[i + 1]
            i += 2
        elif argv[i] == "--kind" and i + 1 < len(argv):
            kind = argv[i + 1]
            i += 2
        elif argv[i] == "--suites" and i + 1 < len(argv):
            suites = tuple(argv[i + 1].split())
            i += 2
        else:
            pos.append(argv[i])
            i += 1
    return pos, module, kind, suites


def main() -> None:
    pos, module, kind, suites = parse_args(sys.argv[1:])
    job = pos[0]
    if job == "suites":
        print("\n".join(module_suites(pos[1])))
        return
    build = Path(pos[1]).resolve()
    if job == "suite-args":
        suites = suites or module_suites(pos[2])
        suite_set = set(suites)
        args = [a for s in suites for a in ("--suite", s)]
        # Meson's --suite name also matches sub-suites (<other>:<name>), such as shell:wallpaper for wallpaper.
        for s in sorted({s for t in load(build, "tests") for s in t["suite"] if ":" in s}):
            proj, sub = s.split(":", 1)
            if proj not in suite_set and sub in suite_set:
                args += ["--no-suite", s]
        print("\n".join(args))
        return
    if job == "stamp":
        if not module:
            sys.exit("build-targets.py stamp requires --module")
        print_stamp(build, load(build, "targets"), load(build, "tests"), module, kind)
        return
    if stale(build):
        sys.exit(3)
    targets, tests = load(build, "targets"), load(build, "tests")
    if job == "app":
        wanted = app_targets(targets, tests, module)
    else:
        pattern = pos[2] if len(pos) > 2 else ""
        eligible_tests = tests if module is None else [t for t in tests if test_in_module(t, module)]
        if suites:
            eligible_tests = [t for t in eligible_tests if test_in_suites(t, suites)]
        needed = {d for t in eligible_tests if matches(t, pattern) for d in t["depends"]}
        wanted = [t for t in targets if t["id"] in needed]
    names = outputs(build, wanted)
    if names:
        print("\n".join(names))


main()
