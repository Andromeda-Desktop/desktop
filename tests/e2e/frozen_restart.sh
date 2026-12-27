#!/usr/bin/env bash
# A frozen desktop comes back by itself (shell/src/app/frozen_end.h). The script plays systemd: it starts the shell and
# the lock process as their services do. Both freeze for real: a settings file becomes a pipe that nobody writes to,
# and reading it holds the main loop for ever.
# F1: a locked session whose shell and lock screen freeze: each writes its report, ends itself after 13 to 20 s with a
#     failure for its unit, and starts again; the session stays locked meanwhile and the new lock screen locks it again.
# F2: the freeze report tells it all: the next start adds no second report.
# F3: a start that freezes ends itself too, after 28 to 36 s; a process that systemd did not start stays.
# F4: while the compositor gives no answer either, the shell waits for it: the end comes that much later.
# Writes shell.log, lock.log and andromeda.log to $OUT (default ./artifacts/frozen-restart).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/frozen-restart}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  WAIT_S=15
  SETTINGS=$HOME/.local/state/andromeda/shell/overrides.toml
  C=$HOME/.local/state/andromeda/crashes
  now() { date +%s%3N; }
  kill %1; wait %1 2> /dev/null || true

  # A start by systemd: SYSTEMD_EXEC_PID names the process itself. Leaves the pid in NAME.pid, the code in NAME.code.
  service() { # NAME [ARG]
    local name=$1; shift
    rm -f "$OUT/$name.code" "$OUT/$name.pid"
    (
      code=0
      sh -c '\''echo $$ > "$0.pid"; SYSTEMD_EXEC_PID=$$ exec "$@"'\'' "$OUT/$name" "$NOCTALIA" "$@" >> "$OUT/$name.log" 2>&1 || code=$?
      echo "$code $(now)" > "$OUT/$name.code"
    ) &
    wait_for "$name did not start" test -s "$OUT/$name.pid"
  }
  pid() { cat "$OUT/$1.pid"; }
  ended() { [[ -s $OUT/$1.code ]]; }
  answers() { timeout 2 "$NOCTALIA" msg status > /dev/null 2>&1; }
  served() { timeout 2 busctl --user status org.andromeda.Lock1 > /dev/null 2>&1; }
  locked_times() { (($(grep -c "session is locked" "$OUT/andromeda.log" || true) >= $1)); }
  # The reader that comes next waits for ever.
  block() { mkfifo "$SETTINGS.pipe"; mv "$SETTINGS.pipe" "$SETTINGS"; }
  unblock() { rm -f "$SETTINGS"; }
  # The newest freeze report of a pid: a shell that waited for the held compositor has one for that wait too.
  report() { ls "$C" 2> /dev/null | grep -- "-$1-freeze.txt$" | sed "s|^|$C/|" | tail -n 1; }
  # NAME PID SINCE MIN MAX: it ended itself with a failure in that many ms, and its report says so.
  ended_itself() {
    local code at took
    WAIT_S=45 wait_for "$1 did not end itself" ended "$1"
    read -r code at < "$OUT/$1.code"; took=$((at - $3))
    [[ $code == 70 ]] || fail "$1 ended with $code"
    ((took >= $4 && took <= $5)) || fail "$1 ended after $took ms, want $4 to $5"
    grep -q "^it ended itself after .* for a new start$" "$(report "$2")" || fail "$1: $(cat "$(report "$2")")"
    echo "$1 ended itself after $took ms"
  }

  service shell
  service lock lock
  wait_for "the shell does not answer" answers
  wait_for "org.andromeda.Lock1 is not served" served
  busctl --user call org.andromeda.Lock1 /org/andromeda/Lock1 org.andromeda.Lock1 Lock s user > /dev/null
  wait_for "F1: did not lock" locked_times 1
  shell=$(pid shell) lock=$(pid lock)
  start=$(now)
  block
  frozen() { [[ -n $(report "$shell") && -n $(report "$lock") ]]; }
  wait_for "F1: not frozen" frozen
  unblock
  ended_itself shell "$shell" "$start" 13000 20000
  ended_itself lock "$lock" "$start" 13000 20000
  ! grep -q "session unlocked" "$OUT/andromeda.log" || fail "F1: the freeze unlocked the session"
  service shell
  service lock lock
  wait_for "F1: the new shell does not answer" answers
  wait_for "F1: the new lock process does not lock again" locked_times 2
  ! grep -q "session unlocked" "$OUT/andromeda.log" || fail "F1: the restart unlocked the session"
  echo "F1 pass: a frozen shell and a frozen lock screen start again, and the session stays locked"

  noted() { ls "$HOME/.local/state/andromeda/running/andromeda-shell-$(pid shell).txt" > /dev/null 2>&1; }
  wait_for "F2: the new shell has no note" noted
  sleep 1
  for old in "$shell" "$lock"; do
    [[ $(ls "$C" | grep -c -- "-$old[-.]") == 1 ]] || fail "F2: not one report: $(ls "$C")"
  done
  echo "F2 pass: one freeze, one report"

  kill "$(pid shell)" "$(pid lock)"
  wait_for "F3: the shell does not end" ended shell
  wait_for "F3: the lock process does not end" ended lock
  block
  start=$(now)
  service shell
  "$NOCTALIA" lock > "$OUT/lock-by-hand.log" 2>&1 &
  hand=$!
  ended_itself shell "$(pid shell)" "$start" 28000 36000
  sleep 3
  kill -0 "$hand" 2> /dev/null || fail "F3: the process started by hand ended"
  kill -KILL "$hand"
  unblock
  echo "F3 pass: a start that freezes ends itself, a process started by hand stays"

  service shell
  wait_for "F4: the shell does not answer" answers
  start=$(now)
  block
  "$ANDROMEDA" stall-frame "9000 kernel" > /dev/null
  ended_itself shell "$(pid shell)" "$start" 18000 29000
  unblock
  echo "F4 pass: a held compositor gets its time"
  echo PASS
'
