#!/usr/bin/env bash
# Settings › Software Update after an Andromeda update from a terminal: the notice to restart stands above the updates
# that still wait, each with its own button, and it stays when Settings and the shell start again. A new session has the
# new version and shows no notice. The mock is tests/e2e/mock_update.py; $ANDROMEDA_TEST_PROGRAM_DIR stands for /usr/bin.
# Screenshots in $OUT.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-update-restart}
source "$(dirname "$0")/lib.sh"
export POINTER=$ROOT/compositor/build-debug/tests/pointer-client
MOCK="$(cd "$(dirname "$0")" && pwd)/mock_update.py"
export MOCK
PROGRAMS_HOME=$RUNTIME # the second session has a runtime directory of its own
PROGRAMS=$RUNTIME/programs
export ANDROMEDA_TEST_PROGRAM_DIR=$PROGRAMS
mkdir -p "$PROGRAMS" "$OUT"
touch "$PROGRAMS/andromeda" "$PROGRAMS/andromeda-shell"
sleep 1.1 # real time: installed before the session, and the times count in seconds
STUB=$RUNTIME/store
export STUB
mkdir -p "$STUB"
touch "$STUB/go"
: > "$OUT/calls.txt"

export BEFORE_NOCTALIA='
  python3 "$MOCK" "$OUT/calls.txt" > "$OUT/mock.log" 2>&1 &
  mock=$!
  python3 "$(dirname "$MOCK")/store_stub.py" "$STUB" > "$OUT/store.log" 2>&1 &
  WAIT_S=5 wait_for "mock update did not start" grep -q ready "$OUT/mock.log"
'
(
  boot_headless 1
  with_noctalia '
  needed() { grep -q "installed updates need a restart: Andromeda$" "$1"; }
  page() { "$NOCTALIA" msg settings-open software-update > /dev/null; settle_shell; sleep 1; } # real time: the page slides in
  page
  if grep "need a restart" "$OUT/noctalia.log"; then echo "FAIL: a session that runs the installed version asks for a restart"; exit 1; fi
  sleep 1 # real time: the update comes after the session started, in seconds

  # What pacman and dpkg do: the new file takes the place of the old one, with the time of the package.
  for program in andromeda andromeda-shell; do
    touch -d "3 days ago" "$ANDROMEDA_TEST_PROGRAM_DIR/$program.new"
    mv "$ANDROMEDA_TEST_PROGRAM_DIR/$program.new" "$ANDROMEDA_TEST_PROGRAM_DIR/$program"
  done
  dbus-send --session --print-reply --dest=org.andromeda.Update1 /org/andromeda/Update1 org.andromeda.Update1.Check > /dev/null
  WAIT_S=5 wait_for "an Andromeda update from a terminal went unnoticed" needed "$OUT/noctalia.log"
  sleep 1.6 # real time: the mock answers a check after 1 s
  grim "$OUT/1-updated.png"
  "$NOCTALIA" msg settings-close > /dev/null
  page
  grim "$OUT/2-reopened.png"

  # The shell starts again, on the new files: it reads the same answer.
  kill %?NOCTALIA
  wait %?NOCTALIA 2> /dev/null || true
  "$NOCTALIA" > "$OUT/noctalia-2.log" 2>&1 &
  poll_for 10 "$NOCTALIA" msg settings-close > /dev/null 2>&1 || true
  page
  needed "$OUT/noctalia-2.log" || { echo "FAIL: the notice is gone after the shell started again"; exit 1; }
  for mode in light dark; do
    "$NOCTALIA" msg theme-mode-set "$mode" > /dev/null
    sleep 0.5
    grim "$OUT/3-shell-restarted-$mode.png"
  done

  # Nothing else waits.
  kill "$mock"; wait "$mock" 2> /dev/null || true
  MOCK_UPDATES=0 python3 "$MOCK" "$OUT/calls.txt" > "$OUT/mock-2.log" 2>&1 &
  WAIT_S=5 wait_for "the second mock did not start" grep -q ready "$OUT/mock-2.log"
  "$NOCTALIA" msg settings-close > /dev/null
  "$NOCTALIA" msg theme-mode-set light > /dev/null
  page
  grim "$OUT/4-nothing-else.png"
'
)

# After the restart nothing waits: the new session started on the new files.
sleep 1.1 # real time: as above
RUNTIME=$(mktemp -d /tmp/dsk.XXXX)
OUT=$OUT/new-session
mkdir -p "$OUT"
: > "$OUT/calls.txt"
boot_headless 1
with_noctalia '
  "$NOCTALIA" msg settings-open software-update > /dev/null
  wait_calls "^GetAll" 1
  sleep 1 # real time: the answer and the page
  grim "$OUT/5-new-session.png"
'
if grep "need a restart" "$OUT/noctalia.log"; then echo "FAIL: the notice outlived the restart"; exit 1; fi
rm -rf "$PROGRAMS_HOME"
echo PASS
