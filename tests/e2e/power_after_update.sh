#!/usr/bin/env bash
# A restart asked for during a system update waits for it, and the desktop stays usable: U1 a sleep still runs. U2 an app
# opened meanwhile is not lost when the update ends: the "apps are still open" sheet shows, and the restart goes on once
# that app is closed. The shot, calls.txt and the logs go to $OUT (default ./artifacts/power-after-update).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/power-after-update}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
export E2E=$ROOT/tests/e2e
# A window that ignores a close request, as an app does while it asks about unsaved work.
export UNSAVED=$ROOT/compositor/build-debug/tests/seat-log-client
BEFORE_NOCTALIA='
  python3 "$E2E/mock_people.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  MOCK_RUNNING=1 python3 "$E2E/mock_update.py" "$OUT/update-calls.txt" > "$OUT/mock-update.log" 2>&1 &
  poll_for 5 busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status org.andromeda.System1 > /dev/null 2>&1
  poll_for 5 grep -q ready "$OUT/mock-update.log"
'
with_noctalia '
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  app_open() { "$ANDROMEDA" windows --json | jq -e "any(.[]; .title == \"unsaved\")" > /dev/null; }
  sheet_up() { "$ANDROMEDA" layers --json | jq -e "any(.[]; .namespace == \"andromeda-power-overlay\" and .mapped)" > /dev/null; }
  called() { grep -qx "$1" "$OUT/calls.txt" 2> /dev/null; }

  "$NOCTALIA" msg session reboot > /dev/null
  sleep 2 # the wait is asked for over the bus
  called "Power reboot" && fail "U1: the restart did not wait for the update"
  "$NOCTALIA" msg session suspend > /dev/null
  wait_for "U1: the waiting restart holds back a sleep" called "Power suspend"
  echo "U1 pass: the restart waits and blocks nothing"

  SEAT_LOG_APP_ID=test.unsaved "$UNSAVED" unsaved > "$OUT/app.log" 2>&1 &
  app=$!
  wait_for "the app did not open" app_open
  settle_shell
  busctl --address="$DBUS_SESSION_BUS_ADDRESS" call org.andromeda.UpdateHelper1 /org/andromeda/UpdateHelper1 dsk.test.Update EndRun
  wait_for "U2: no sheet for the app opened during the update" sheet_up
  settle_shell; sleep 1; grim "$OUT/sheet.png" # real time: the sheet moves in
  app_open || fail "U2: the end of the update killed the open app"
  called "Power reboot" && fail "U2: the restart did not ask for the open app"
  kill "$app"
  wait_for "U2: the restart did not go on after the app closed" called "Power reboot"
  echo "U2 pass: an app opened during the wait is asked for"
  echo PASS
'
