#!/usr/bin/env bash
# What the desktop leaves behind when it cannot go on, with developer diagnostics off (protocol/stall_watch.h,
# protocol/run_record.h):
# C1: a compositor main thread stuck for 3 s writes a freeze report while it is still stuck, with the blocked call.
# C2: killed in that freeze, its last log lines are on disk, and the next start reports the run and names the freeze.
# C3: a render-thread job stuck for 4.5 s writes a report of its own, and how long it took.
# C4: a proper end leaves nothing to report.
# S1: a shell whose main thread hangs writes a freeze report meanwhile; S2: killed, the next start reports it with its
# last log lines; S3: a proper end leaves nothing.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/last-moments}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"; mkdir -p "$OUT"
fail() { echo "FAIL: $*" >&2; exit 1; }
# with FILES TEXT: the first of FILES (a glob) that holds a line matching TEXT.
with() { # The glob splits into files.
  # shellcheck disable=SC2086
  grep -ls -- "$2" $1 | head -n 1
}
found() { [[ -n $(with "$1" "$2") ]]; }
export -f fail with found

CRASHES=$RUNTIME/one/xdg-state/andromeda/crashes RUNNING=$RUNTIME/one/xdg-state/andromeda/running
mkdir -p "$RUNTIME/one"
printf '[general]\nautostart = []\n' > "$RUNTIME/one.toml"
start() {
  rm -f "$RUNTIME"/one/andromeda-* "$RUNTIME"/one/wayland-*
  headless_compositor "$RUNTIME/one" 1 "$RUNTIME/one.toml" XDG_CACHE_HOME="$RUNTIME/one/cache" > "$OUT/compositor-$1.log" 2>&1 &
  pid=$!
  wait_compositor "$pid" "$RUNTIME/one/andromeda-wayland-0.sock" || fail "the compositor did not start"
  poll_for 5 grep -qs '^boot: ' "$RUNNING/andromeda-$pid.txt" || fail "no note of the running compositor"
}
ipc() { ANDROMEDA_SOCKET="$RUNTIME/one/andromeda-wayland-0.sock" timeout 5 "$ANDROMEDA" "$@" > /dev/null; }

start 1
ipc stall-frame 8000
poll_for 6 found "$CRASHES/andromeda-*-$pid-freeze.txt" '^log:$' || fail "C1: no report during the freeze"
freeze=$(with "$CRASHES/andromeda-*-$pid-freeze.txt" '^log:$')
! grep -q '^it went on' "$freeze" || fail "C1: the report came after the stall"
grep -q '^signal: freeze$' "$freeze" || fail "C1: $(head -n 6 "$freeze")"
grep -q '^#[0-9]* 0x[0-9a-f]* .*+0x[0-9a-f]* usleep$' "$freeze" || fail "C1: no blocked call: $(cat "$freeze")"
echo "C1 pass: a freeze is on disk with its stack while it lasts"

killed=$pid
kill -KILL "$pid"; wait "$pid" 2> /dev/null || true
grep -q '\[INF\]' "$RUNTIME/one/cache/andromeda/andromeda.log" || fail "C2: the log file of the killed run is empty"
start 2
poll_for 5 found "$CRASHES/andromeda-*-$killed.txt" '^log:$' || fail "C2: no report of the killed run: $(ls "$CRASHES")"
report=$(with "$CRASHES/andromeda-*-$killed.txt" '^log:$')
grep -q '^signal: killed$' "$report" || fail "C2: $(head -n 8 "$report")"
grep -qF "had frozen before: $freeze" "$report" || fail "C2: the freeze is not named: $(head -n 8 "$report")"
grep -q '\[INF\]' "$report" || fail "C2: no log line: $(cat "$report")"
echo "C2 pass: the next start reports the killed compositor"

ipc stall-submit 4500
poll_for 8 found "$CRASHES/andromeda-render-*-$pid-freeze.txt" '^it went on after 4' || fail "C3: $(cat "$CRASHES"/andromeda-render-* 2>&1)"
grep -q nanosleep "$(with "$CRASHES/andromeda-render-*-$pid-freeze.txt" '^log:$')" || fail "C3: no stuck job in the stack"
echo "C3 pass: a stuck GPU job has a report with its length"

before=$(ls "$CRASHES")
kill -TERM "$pid"; wait "$pid" || fail "C4: the compositor ended with $?"
[[ -z $(ls "$RUNNING") ]] || fail "C4: a proper end leaves $(ls "$RUNNING")"
start 3
kill -TERM "$pid"; wait "$pid" || fail "C4: the compositor ended with $?"
[[ $(ls "$CRASHES") == "$before" ]] || fail "C4: a proper end gave a report: $(ls "$CRASHES")"
echo "C4 pass: a proper end leaves nothing"

boot_headless 1
HOLD="$(cd "$(dirname "$0")" && pwd)/hold_main_thread.py"
with_noctalia '
  C="$HOME/.local/state/andromeda/crashes" R="$HOME/.local/state/andromeda/running"
  kill %1; wait %1 2> /dev/null || true
  [[ -z $(ls "$R" | grep andromeda-shell-) ]] || fail "S3: a proper end leaves $(ls "$R")"
  ! found "$C/andromeda-shell-*" . || fail "S3: a proper end gave a report: $(ls "$C")"
  echo "S3 pass: a proper end leaves nothing"

  python3 '"$HOLD"' 6 "$NOCTALIA" > "$OUT/noctalia-2.log" 2>&1 &
  holder=$!
  poll_for 10 "$NOCTALIA" msg status > /dev/null 2>&1 || fail "S1: the shell does not answer"
  shell=$(pgrep -P "$holder")
  kill -USR1 "$holder"
  held() { "$NOCTALIA" msg status > /dev/null 2>&1 & grep -q "^holding" "$OUT/noctalia-2.log"; }
  poll_for 10 held || fail "S1: the main thread was not held"
  poll_for 5 found "$C/andromeda-shell-*-$shell-freeze.txt" "^log:$" || fail "S1: no report during the freeze: $(ls "$C")"
  ! found "$C/andromeda-shell-*-freeze.txt" "^it went on" || fail "S1: the report came after the hang"
  echo "S1 pass: a frozen shell is on disk while it hangs"

  kill -KILL "$shell"; wait "$holder" 2> /dev/null || true
  "$NOCTALIA" > "$OUT/noctalia-3.log" 2>&1 &
  poll_for 10 found "$C/andromeda-shell-*-$shell.txt" "had frozen before" || fail "S2: no report of the killed shell: $(ls "$C")"
  grep -q "\[INF\]" "$(with "$C/andromeda-shell-*-$shell.txt" "^log:$")" || fail "S2: the report has no log line"
  echo "S2 pass: the next start reports the killed shell"
'
