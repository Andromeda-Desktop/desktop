#!/usr/bin/env python3
"""Why the next build compiles what it compiles: the causes, the largest first, without building.

  tools/build-why.py <build dir> [targets...]

ninja explains every step on its own. Here each step counts for the change that started it: a file that changed, a
command that changed, a missing or a failed output. Steps that only follow an earlier step count for that one's causes.
"""
import collections
import fcntl
import hashlib
import os
import re
import subprocess
import sys

CAUSES = [
    (re.compile(r"(?:restat of )?output (\S+) older than most recent input (\S+)"), "changed: {1}"),
    (re.compile(r"recorded mtime of (\S+) older than most recent input (\S+)"), "changed: {1}"),
    (re.compile(r"command line changed for (\S+)"), "other compiler or linker command"),
    (re.compile(r"command line not found in log for (\S+)"), "never built here"),
    (re.compile(r"output (\S+) doesn't exist"), "output missing"),
    (re.compile(r"output (\S+) of phony edge with no inputs doesn't exist"), "output missing"),
    (re.compile(r"deps for '?([^\s']+)'? are missing"), "header list missing"),
    (re.compile(r"stored deps info out of date for '?([^\s']+)'?"), "header list out of date"),
    (re.compile(r"depfile '(\S+)' is missing"), "header list missing"),
    (re.compile(r"(\S+) has no in-edge and is missing"), "source file missing"),
]
ALWAYS = "runs at every build; what follows it runs only when its output changed"
SETUP = "[0/1] Regenerating build files"
FOLLOWS = re.compile(r"(\S+) is dirty")
STEP = re.compile(r"\[\d+/(\d+)\] ")


def causes(text):
    """(steps to run, {cause: outputs}, lines not understood)"""
    found, unknown, steps, always = collections.defaultdict(list), [], 0, False
    for line in text.splitlines():
        if step := STEP.match(line):
            steps = int(step[1])
            if always:
                found[ALWAYS].append(line[step.end():])
            always = False
        if not line.startswith("ninja explain: "):
            continue
        line = line.removeprefix("ninja explain: ")
        for pattern, name in CAUSES:
            if match := pattern.match(line):
                found[name.format(*match.groups())].append(match[1])
                break
        else:
            if line == "PHONY is dirty":  # meson's name for "always out of date"
                always = True
            elif not FOLLOWS.fullmatch(line):
                unknown.append(line)
    return steps, found, unknown


def explain(build, targets):
    # A running ninja appends to the logs this one reads (tools/build.sh holds the same lock for a build).
    key = hashlib.md5(os.path.realpath(build).encode()).hexdigest()[:16]
    with open(f"/tmp/desktop-build-dir.{key}.lock", "a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            sys.exit(f"build-why: a build runs in {build}; ask again when it is done")
        return subprocess.run(["ninja", "-C", build, "-n", "-d", "explain", *targets], text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def main(args):
    if not args or args[0].startswith("-"):
        sys.exit(__doc__)
    if not os.path.exists(f"{args[0]}/build.ninja"):
        sys.exit(f"build-why: {args[0]} is not a build folder")
    run = explain(args[0], args[1:])
    if run.returncode:
        sys.exit(run.stdout[-2000:])
    steps, found, unknown = causes(run.stdout)
    if SETUP in run.stdout.splitlines():
        print("meson sets the folder up again first; ask again after the next build")
        for name in FOLLOWS.findall(run.stdout):
            if not os.path.exists(os.path.join(args[0], name)):
                found["build files that are gone"].append(name)
    elif not steps:
        print("nothing to build")
        return
    else:
        print(f"up to {steps} steps to run")
    root = os.path.realpath(".")
    for cause, outputs in sorted(found.items(), key=lambda item: -len(item[1])):
        if cause.startswith("changed: "):
            path = os.path.realpath(os.path.join(args[0], cause.removeprefix("changed: ")))
            cause = "changed: " + (os.path.relpath(path, root) if path.startswith(root + "/") else path)
        print(f"{len(outputs):6}  {cause}")
        print(f"        such as {outputs[0]}")
    for line in unknown[:10]:
        print(f"     ?  {line}")


if __name__ == "__main__":
    main(sys.argv[1:])
