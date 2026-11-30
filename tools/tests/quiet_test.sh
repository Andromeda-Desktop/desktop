#!/usr/bin/env bash
# Checks the summaries tools/quiet.sh prints for saved build and test logs.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
q=$here/../quiet.sh
# The fixture logs hold absolute paths under /data/desktop; a worktree has another root.
fx=$(mktemp -d)
src=$(mktemp -d)
ledger=$(mktemp)
tmpd=$(mktemp -d)
export QUIET_TMP=$tmpd/q
trap 'rm -rf "$fx" "$src" "$ledger" "$tmpd"' EXIT
for f in "$here"/quiet-fixtures/*; do
  sed "s#/data/desktop#$(cd "$here/../.." && pwd)#g" "$f" > "$fx/${f##*/}"
done
fail=0

expect() {
  local name=$1 want=$2 got
  got=$("${@:3}")
  if [ "$got" = "$want" ]; then
    echo "pass $name"
  else
    echo "FAIL $name"
    diff <(echo "$want") <(echo "$got") | sed 's/^/  /'
    fail=1
  fi
}

expect gcc "shell/src/app/application.cpp:42: 'foo' was not declared in this scope
shell/src/app/application.h:17: expected ';' after class definition
shell/src/ui/panel.cpp:88: undefined reference to \`Panel::layout()'" \
  "$q" parse-build "$fx/gcc.log" shell/build-f7

expect rustc "system/src/power.rs:41: cannot find value \`level\` in this scope
system/src/main.rs:12: expected one of \`,\` or \`}\`, found \`;\`" \
  "$q" parse-build "$fx/rustc.log" system

expect meson "design_lint: shell/src/shell/live_activity/island_lane_layout.h:9 S1 float size literal 8.0F; use a token or scale
clipboard_storage_permissions: clipboard_storage_permissions_test: legacy history was not loaded
wake_timer: (no output)
2 passed, 3 failed" \
  "$q" parse-meson "$fx/testlog.json"

expect cargo "pair::tests::rejects_short_code: link/crates/link-core/src/pair.rs:120: assertion \`left == right\` failed
6 passed, 1 failed" \
  "$q" parse-cargo "$fx/cargo-test.log" link

expect rustc-max3 "system/src/a.rs:1: cannot find value \`a\` in this scope
system/src/b.rs:2: cannot find value \`b\` in this scope
system/src/c.rs:3: cannot find value \`c\` in this scope" \
  "$q" parse-build "$fx/rustc3.log" system

expect cargo-doctest "link/crates/link-core/src/lib.rs:4: failed to resolve: use of undeclared crate or module \`foo\`
doctest failed, to rerun pass \`-p link-core --doc\`
test link: 2 passed, 0 failed log=$fx/cargo-doctest.log" \
  "$q" report-cargo link "$fx/cargo-doctest.log" 101 link

# The fake module counts its runs in a file and fails, so a reused result shows as no new run with the same exit code.
git -C "$src" init -q
echo "int a;" > "$src/a.c"
mkdir -p "$src/build/meson-info"
echo '{"buildtype": "debug"}' > "$src/build/meson-info/intro-buildoptions.json"
fake() {
  QUIET_FAKE="echo run >> '$src/.runs'; [ -e '$src/build/out' ] || install -m 755 /dev/null '$src/build/out'
    echo 'a.c:1:1: error: boom' >&2; exit 1" QUIET_FAKE_SRC=$src "$q" build fake "$@"
}
# step [--force]: the build's output, then its exit code and the run count.
step() { fake "$@"; echo "$? $(wc -l < "$src/.runs")"; }
printf '.runs\nbuild\n' > "$src/.git/info/exclude"

nogreen="baseline: fake has no green record; a full 'just test fake' pass on a clean tree writes one"
expect cache-miss "a.c:1: boom
build fake: FAILED log=$QUIET_TMP-build/fake.log
$nogreen
1 1" step
expect cache-hit "cached: a.c:1: boom
cached: build fake: FAILED log=$QUIET_TMP-build/fake.log
$nogreen
1 1" step
echo "int b;" >> "$src/a.c"
expect cache-source-changed "a.c:1: boom
build fake: FAILED log=$QUIET_TMP-build/fake.log
$nogreen
1 2" step
expect cache-force "a.c:1: boom
build fake: FAILED log=$QUIET_TMP-build/fake.log
$nogreen
1 3" step --force
echo '{"buildtype": "release"}' > "$src/build/meson-info/intro-buildoptions.json"
expect cache-config-changed "a.c:1: boom
build fake: FAILED log=$QUIET_TMP-build/fake.log
$nogreen
1 4" step
rm "$src/build/out"
expect cache-output-deleted "a.c:1: boom
build fake: FAILED log=$QUIET_TMP-build/fake.log
$nogreen
1 5" step
expect cache-hit-again "cached: a.c:1: boom
cached: build fake: FAILED log=$QUIET_TMP-build/fake.log
$nogreen
1 5" step

# The fake test prints a cargo test log. A green record needs a full pass on a clean tree; a failed run names what changed
# since the record; a ledger line turns its test into a known failure.
commit() { git -C "$src" add a.c && git -C "$src" -c user.name=t -c user.email=t@t commit -q -m "$1" && git -C "$src" rev-parse HEAD; }
green() { git -C "$src" rev-parse -q --verify refs/green/fake || echo none; }
pass='echo "test a::ok ... ok"; echo "test result: ok. 1 passed; 0 failed; 0 ignored"'
bad='echo "test a::ok ... ok"; echo "test a::bad ... FAILED"; echo "test result: FAILED. 1 passed; 1 failed; 0 ignored"; exit 101'
# t <fake command> [filter]: the test's output, its exit code and the green record.
t() { QUIET_LEDGER=$ledger QUIET_FAKE=$1 QUIET_FAKE_SRC=$src "$q" test fake "${@:2}"; echo "$? $(green)"; }
log=$QUIET_TMP-test/fake.log
base=$(commit base)
echo "int c;" >> "$src/a.c"
expect green-not-on-a-dirty-tree "test fake: 1 passed, 0 failed log=$log
0 none" t "$pass"
git -C "$src" checkout -q a.c
expect green-not-on-a-filter-run "test fake: 1 passed, 0 failed log=$log
0 none" t "$pass" a::ok
expect green-on-a-clean-full-pass "test fake: 1 passed, 0 failed log=$log
0 $base" t "$pass"
expect baseline-tree-equals-green "a::bad: (no output)
test fake: 1 passed, 1 failed log=$log
baseline: fake was green at ${base:0:9} and no file of it differs now: environment or flaky. Run it once more with --force; when it passes, add the test to $ledger
1 $base" t "$bad"
echo "int d;" >> "$src/a.c"
next=$(commit next)
echo "int e;" >> "$src/a.c"
expect baseline-names-the-changes "a::bad: (no output)
test fake: 1 passed, 1 failed log=$log
baseline: fake was green at ${base:0:9}. Differs now in 1 files (a.c); commits since: ${next:0:7}; uncommitted: a.c
1 $base" t "$bad"
# Each line differs from the failing test in one key part: the module, then the test name.
printf 'other\ta::bad\tflaky\t2026-12-01\tanother module\nfake\ta::bad2\tflaky\t2026-12-01\tanother test\n' > "$ledger"
expect ledger-needs-module-and-test "a::bad: (no output)
test fake: 1 passed, 1 failed log=$log
baseline: fake was green at ${base:0:9}. Differs now in 1 files (a.c); commits since: ${next:0:7}; uncommitted: a.c
1 $base" t "$bad"
printf 'fake\ta::bad\tflaky\t2026-12-01\ttimer race\n' >> "$ledger"
expect ledger-hit-passes "known (flaky, since 2026-12-01): a::bad: timer race
test fake: 1 passed, 0 failed, 1 known-failing log=$log
0 $base" t "$bad"
git -C "$src" checkout -q a.c
printf 'fake\ta::bad\tbroken\t2026-12-01\twrong expected value\n' > "$ledger"
expect ledger-broken-test-passes "ledger: a::bad did not fail: delete its line in $ledger
test fake: 1 passed, 0 failed log=$log
0 $next" t "$pass"

# check runs only a module that differs from its green record.
: > "$ledger"
c() { QUIET_LEDGER=$ledger QUIET_FAKE=$bad QUIET_FAKE_SRC=$src "$q" check; echo "$?"; }
expect check-skips-a-green-module "test fake: green at ${next:0:9}, no file differs
0" c
echo "int f;" >> "$src/a.c"
expect check-runs-a-changed-module "a::bad: (no output)
test fake: 1 passed, 1 failed log=$log
baseline: fake was green at ${next:0:9}. Differs now in 1 files (a.c); commits since: none; uncommitted: a.c
1" c

exit "$fail"
