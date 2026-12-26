#!/usr/bin/env bash
# Losing the only screen never answers the "apps are still open" sheet of a restart: the app that stays open keeps
# running and nothing restarts, whether the screen goes before the sheet shows (N1) or under it (N2), and the sheet is
# there on the new screen. N3: with no screen the restart still goes on by itself once that app is closed.
# Shots (before, back), calls.txt and the logs go to $OUT (default ./artifacts/power-sheet-no-screen).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/power-sheet-no-screen}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
export E2E=$ROOT/tests/e2e
# A window that ignores a close request, as an app does while it asks about unsaved work.
export UNSAVED=$ROOT/compositor/build-debug/tests/seat-log-client
BEFORE_NOCTALIA='
  python3 "$E2E/mock_people.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  poll_for 5 busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status org.andromeda.System1 > /dev/null 2>&1
'
with_noctalia '
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  app_open() { "$ANDROMEDA" windows --json | jq -e "any(.[]; .title == \"unsaved\")" > /dev/null; }
  sheet_up() { "$ANDROMEDA" layers --json | jq -e "any(.[]; .namespace == \"andromeda-power-overlay\" and .mapped)" > /dev/null; }
  restarted() { grep -qx "Power reboot" "$OUT/calls.txt" 2> /dev/null; }
  waits() { # NAME: nothing was decided without a screen
    app_open || fail "$1: losing the screen killed the open app"
    restarted && fail "$1: losing the screen restarted the computer"
    return 0
  }

  SEAT_LOG_APP_ID=test.unsaved "$UNSAVED" unsaved > "$OUT/app.log" 2>&1 &
  app=$!
  wait_for "the app did not open" app_open
  settle_shell

  "$NOCTALIA" msg power-overlay end reboot > /dev/null
  sleep 1 # the app has its close request; the sheet comes 5 s after it
  "$ANDROMEDA" output-destroy HEADLESS-1 > /dev/null || fail "output-destroy failed"
  sleep 7 # past the time the sheet was due
  waits N1
  "$ANDROMEDA" output-create HEADLESS-1 > /dev/null || fail "output-create failed"
  wait_for "N1: no sheet on the new screen" sheet_up
  settle_shell; sleep 1; grim "$OUT/before.png"
  waits N1
  echo "N1 pass: a screen lost before the sheet decides nothing"

  "$ANDROMEDA" output-destroy HEADLESS-1 > /dev/null || fail "output-destroy failed"
  sleep 3
  waits N2
  "$ANDROMEDA" output-create HEADLESS-1 > /dev/null || fail "output-create failed"
  wait_for "N2: the sheet did not come back" sheet_up
  settle_shell; sleep 1; grim "$OUT/back.png"
  waits N2
  echo "N2 pass: a screen lost under the sheet decides nothing"

  "$ANDROMEDA" output-destroy HEADLESS-1 > /dev/null || fail "output-destroy failed"
  sleep 2
  waits N3
  kill "$app"
  wait_for "N3: the restart did not go on after the last app closed" restarted
  echo "N3 pass: without a screen the restart waits for the app only"
  echo PASS
'
