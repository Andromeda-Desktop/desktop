#!/usr/bin/env bash
# "Lock down" (`andromeda-shell msg session lock-down`, reason "lockdown" of org.andromeda.Lock1) with no shell running: face
# unlock works before it, never starts after it, and stays off when the lock process crashes and locks again.
# Writes lock-*.log, andromeda.log, mock.log and calls.txt to $OUT (default ./artifacts/lock-down).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-down}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
printf '\n[lockscreen]\nface = true\nface_on_request = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

MOCK="$(cd "$(dirname "$0")" && pwd)/mock_gaze.py"
with_noctalia '
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  WAIT_S=5
  STATE=$XDG_RUNTIME_DIR/andromeda/shell/password-required
  count() { grep -c "$1" "$OUT/andromeda.log" || true; }
  reached() { [[ $(count "$1") -ge $2 ]]; }
  verifies() { grep -c "^VerifyStartFor" "$OUT/calls.txt" 2> /dev/null || true; }
  verifying() { [[ $(verifies) -ge $1 ]]; }
  served() { busctl --user status org.andromeda.Lock1 > /dev/null 2>&1; }
  lock() { [[ $(busctl --user call org.andromeda.Lock1 /org/andromeda/Lock1 org.andromeda.Lock1 Lock s "$1") == "b true" ]] \
    || fail "Lock $1 refused"; }
  start_lock() {
    "$NOCTALIA" lock > "$OUT/lock-$1.log" 2>&1 &
    lockpid=$!
    wait_for "org.andromeda.Lock1 is not served" served
  }

  kill %1; wait %1 2> /dev/null || true
  python3 '"$MOCK"' "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  wait_for "the mock did not start" busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status com.gundulabs.Gaze
  wtype -s 3600000 &
  sleep 0.3

  start_lock 1
  lock user
  wait_for "the session did not lock" reached "session is locked" 1
  wait_for "face verify did not start" verifying 1
  busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call com.gundulabs.Gaze /com/gundulabs/Gaze dsk.test.Gaze \
    Finish sssb verify-match usable usable true > /dev/null
  wait_for "a face match did not unlock" reached "session unlocked" 1

  lock lockdown
  wait_for "lock down did not lock" reached "session is locked" 2
  wtype -k Escape
  sleep 1
  [[ $(verifies) == 1 ]] || fail "face unlock ran after a lock down"
  grep -q "^lockdown " "$STATE" || fail "the lock down was not saved: $(cat "$STATE")"

  kill -SEGV "$lockpid"; wait "$lockpid" 2> /dev/null || true
  wait_for "the compositor did not keep the lock" reached "destroyed while locked" 1
  start_lock 2
  wait_for "the new lock process did not lock again" reached "session is locked" 3
  wtype -k Escape
  sleep 1
  [[ $(verifies) == 1 ]] || fail "a crash of the lock process turned face unlock back on"
  echo PASS
'
