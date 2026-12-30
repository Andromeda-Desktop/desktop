#!/usr/bin/env bash
# Usage: tools/verify.sh <feature>. Looks the feature up in docs/map.toml (exact name, else a unique where.sh match),
# builds its module, then runs the test the map names and its scenario. Prints one line that starts with the outcome:
#   PASS      the feature's test ran and passed                                                    exit 0
#   FAIL      the build, the test or the scenario failed (the first error and its log follow)      exit 1
#   SKIPPED   the test ran and reported that this machine cannot run it                            exit 77
#   NOT RUN   the map names a test, and no registered test of the module runs it                   exit 3
#   NO TEST   the map names no test and no scenario                                                exit 4
# A file or script counts as run only when a registered test of the module compiles or calls it. A folder runs the
# module's whole suite, and only when a registered test compiles or calls a file in it (meson) or it lies in a crate
# and holds Rust files (cargo). Build and unit suites reuse tools/quiet.sh results; E2E
# scripts, harness checks and scenarios always run. $VERIFY_MAP and $VERIFY_QUIET replace the map and quiet.sh in
# tools/tests/verify_test.sh.
set -uo pipefail
[ $# -ge 1 ] || { echo "usage: tools/verify.sh <feature>" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
quiet=${VERIFY_QUIET:-tools/quiet.sh}

found=$(python3 -I - "${VERIFY_MAP:-$root/docs/map.toml}" "$*" <<'PY'
import sys
import tomllib

path, query = sys.argv[1], sys.argv[2].lower()
with open(path, "rb") as f:
    features = tomllib.load(f).get("feature", [])
hits = [f for f in features if f["name"].lower() == query]
if not hits:
    hits = [f for f in features
            if query in " ".join([f["name"], " ".join(f.get("keywords", [])), f.get("notes", "")]).lower()]
if len(hits) != 1:
    names = "; ".join(f["name"] for f in hits[:10]) or "none"
    print(f"verify: '{query}' matches {len(hits)} features ({names}); give a full name", file=sys.stderr)
    sys.exit(2)
f = hits[0]
print("\t".join([f["name"], f["build"], f.get("test", ""), f.get("scenario", "")]))
PY
) || exit 2
IFS=$'\t' read -r name build test scenario <<< "$found"
SECONDS=0

fail() {
  echo "verify $name: FAIL $1: ${2:-no error line}"
  [ -z "${3:-}" ] || echo "log: $3"
  exit 1
}

# quiet_log <quiet.sh output>: the log path of its summary line.
quiet_log() { grep -o 'log=[^ ]*' <<< "$1" | tail -n 1 | cut -d= -f2; }

# first_error <log>: the first line that names a failure or a file:line, else the last line.
first_error() {
  sed 's/\x1b\[[0-9;]*[A-Za-z]//g' "$1" | grep -m1 -E '(^|[^A-Za-z])(FAIL|FAILED|Error|error|ERROR|Assertion)|[A-Za-z0-9_./-]+\.[a-z]+:[0-9]+' ||
    tail -n 1 "$1"
}

# suite_tests <map test>: how the module's suite runs it, from the build's own record of its tests. Prints "suite"
# (the whole suite), "test <name>" (one registered test), or "none <why>".
suite_tests() {
  python3 -I - "$root" "$build" "$1" "$("$quiet" dir "$build")" <<'PY'
import json
import os
import subprocess
import sys

root, build, test, where = sys.argv[1:5]
kind, _, place = where.partition(" ")
path = os.path.join(root, test)
apps = "files player viewer editor terminal calculator time store notes markup wallpaper".split()
src = os.path.join(root, "apps", build) if build in apps else os.path.join(root, build)
trees = [src]
subprojects = os.path.join(src, "subprojects")
if os.path.isdir(subprojects):
    trees += [os.path.realpath(os.path.join(subprojects, d)) for d in os.listdir(subprojects)]
inside = any(os.path.realpath(path) == t or os.path.realpath(path).startswith(t + os.sep) for t in trees)

real = os.path.realpath(path)
folder = os.path.isdir(path)
if folder and not inside:
    print(f"none {test} is not part of the {build} module")
    sys.exit()
if kind == "cargo":
    if folder:
        up, crate = real, False
        while up.startswith(src) and not crate:
            crate, up = os.path.isfile(os.path.join(up, "Cargo.toml")), os.path.dirname(up)
        rust = any(n.endswith(".rs") for _, _, names in os.walk(real) for n in names)
        print("suite" if crate and rust else f"none cargo runs no test from {test}")
    elif inside and path.endswith(".rs"):
        print("test " + os.path.splitext(os.path.basename(path))[0])
    else:
        print(f"none cargo does not run {test}")
    sys.exit()
info = os.path.join(root, place, "meson-info")
try:
    with open(os.path.join(info, "intro-tests.json")) as f:
        tests = json.load(f)
    with open(os.path.join(info, "intro-targets.json")) as f:
        targets = json.load(f)
except OSError:
    print(f"none {place} has no record of its tests")
    sys.exit()
if place == "build":
    suites = set(subprocess.check_output(
        ["python3", os.path.join(root, "tools/build-targets.py"), "suites", build], text=True
    ).split())
    tests = [t for t in tests if any(s.partition(":")[0] in suites for s in t.get("suite", []))]
if folder:
    def below(p):
        p = os.path.realpath(p)
        return p == real or p.startswith(real + os.sep)
    built = {t["id"] for t in targets for s in t["target_sources"] if any(below(p) for p in s.get("sources", []))}
    ran = any(built & set(t["depends"]) or any(a.startswith("/") and below(a) for a in t["cmd"]) for t in tests)
    print("suite" if ran else f"none no test of the {build} suite comes from {test}")
    sys.exit()
if not os.path.exists(path):
    names = [t["name"] for t in tests if t["name"] == test]
elif path.endswith((".sh", ".py")):
    names = [t["name"] for t in tests if any(os.path.realpath(a) == real for a in t["cmd"])]
else:
    built = [t for t in targets if any(os.path.realpath(p) == real
             for s in t["target_sources"] for p in s.get("sources", []))]
    groups = [t for t in built if t.get("name", "").startswith("test-")]
    group_ids = {t["id"] for t in groups}
    group_programs = {f for t in groups for f in t["filename"]}
    ordinary = {t["id"] for t in built} - group_ids
    selector = os.path.basename(path).removesuffix("_test.cpp")
    names = [t["name"] for t in tests if ordinary & set(t["depends"])
             or (t["cmd"][0] in group_programs and t["cmd"][1:2] == [selector]
                 and t["name"] == selector)]
names = sorted(set(names))
if not names:
    print(f"none no test of the {build} suite runs {test}")
elif len(names) == 1:
    print("test " + names[0])
else:
    print("suite")
PY
}

out=$("$quiet" build "$build" | grep -v ': still running (' | sed 's/^cached: //') ||
  fail "build $build" "$(head -n 1 <<< "$out")" "$(quiet_log "$out")"
done_parts=("build $build")
outcome=PASS

case $test in
  '') [ -n "$scenario" ] || outcome="NO TEST" ;;
  tests/e2e/*.sh)
    n=$(basename "$test" .sh) log=/tmp/andromeda-e2e/$n.log
    mkdir -p /tmp/andromeda-e2e
    bash "$test" > "$log" 2>&1
    case $? in
      0) done_parts+=("e2e $n") ;;
      77)
        outcome=SKIPPED
        done_parts+=("e2e $n: $(tail -n 1 "$log")")
        ;;
      *) fail "e2e $n" "$(first_error "$log")" "$log" ;;
    esac
    ;;
  compositor/tests/harness*)
    frag=${test#compositor/tests/harness}
    frag=${frag#/}
    frag=${frag#checks/}
    frag=${frag%.sh}
    log=/tmp/andromeda-test/harness.log
    mkdir -p /tmp/andromeda-test
    NO_COLOR=1 bash compositor/tests/harness/check.sh compositor/build-debug/andromeda ${frag:+"$frag"} > "$log" 2>&1 ||
      fail "harness ${frag:-all}" "$(first_error "$log")" "$log"
    done_parts+=("harness ${frag:-all}")
    ;;
  *)
    read -r how what <<< "$(suite_tests "$test")"
    case $how in
      none)
        outcome="NOT RUN"
        done_parts+=("$what")
        ;;
      *)
        [ "$how" = test ] || what=
        out=$("$quiet" test "$build" ${what:+"$what"} | grep -v ': still running (' | sed 's/^cached: //') ||
          fail "test $build${what:+ $what}" "$(head -n 1 <<< "$out")" "$(quiet_log "$out")"
        count=$(grep -m1 -oE '[0-9]+ passed' <<< "$out" || echo ok)
        if [ "$count" = "0 passed" ]; then
          outcome="NOT RUN"
          done_parts+=("no test of the $build suite is named $what")
        else
          done_parts+=("test $build${what:+ $what}: $count")
        fi
        ;;
    esac
    ;;
esac

if [ -n "$scenario" ]; then
  out=$(python3 tools/scenario.py "$scenario") || fail "scenario" "$(sed -n 2p <<< "$out" | sed 's/^ *//') ($(head -n 1 <<< "$out"))"
  done_parts+=("scenario $(basename "$scenario" .toml)")
fi

joined=$(printf '%s, ' "${done_parts[@]}")
echo "verify $name: $outcome (${joined%, }) ${SECONDS}s"
case $outcome in
  PASS) exit 0 ;;
  SKIPPED) exit 77 ;;
  "NOT RUN") exit 3 ;;
  *) exit 4 ;;
esac
