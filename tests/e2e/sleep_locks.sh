#!/usr/bin/env bash
# Every sleep the session starts locks it first while Lock Before Sleep is on: Sleep in the power menu, and the session
# commands that the power key and the Control Center run. With the setting off the same command sleeps unlocked. The mock
# logind sends PrepareForSleep for each power call, through andromeda-system. Writes noctalia.log, andromeda.log and
# calls.txt to $OUT (default ./artifacts/sleep-locks).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/sleep-locks}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
SLEEP_ON_TEST_BUS=1 boot_headless 1
printf '\n[lockscreen]\nface = true\nface_on_request = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

MOCK="$(cd "$(dirname "$0")" && pwd)/mock_gaze.py"
with_noctalia '
  CONFIG=$HOME/.config/andromeda/shell/config.toml
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  WAIT_S=5
  gaze() { busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call com.gundulabs.Gaze "$@" > /dev/null; }
  locked() { "$NOCTALIA" msg status | grep -q "\"locked\": true"; }
  unlocked() { "$NOCTALIA" msg status | grep -q "\"locked\": false"; }
  asleep() { [[ $(grep -c "sleep.* ready for sleep" "$OUT/andromeda.log") -ge $1 ]]; }
  slept=0
  # sleeps NAME METHOD CMD...: CMD reaches logind as METHOD and the compositor lets the sleep go on.
  sleeps() {
    local name=$1 method=$2
    slept=$((slept + 1))
    : > "$OUT/calls.txt"
    "${@:3}" > /dev/null
    wait_for "$name: logind never received $method" grep -q "^$method" "$OUT/calls.txt"
    wait_for "$name: the sleep was never released" asleep "$slept"
  }
  wake() { gaze /org/freedesktop/login1 dsk.test.Gaze Sleep b false; }
  locks() {
    sleeps "$@"
    locked || fail "$1: the session slept unlocked"
    : > "$OUT/calls.txt"
    wake
    locked || fail "$1: the session woke unlocked"
    wait_for "$1: face verify did not start" grep -q "^VerifyStartFor" "$OUT/calls.txt"
    gaze /com/gundulabs/Gaze dsk.test.Gaze Finish sssb verify-match usable usable true
    wait_for "$1: a face match did not unlock" unlocked
  }
  menu_sleep() {
    "$NOCTALIA" msg power-overlay
    settle_shell
    wtype -k Right -k Return
  }

  kill %1; wait %1 2> /dev/null || true
  python3 '"$MOCK"' "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  wait_for "the mock did not start" busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status com.gundulabs.Gaze \
    > /dev/null 2>&1
  start_andromeda_system
  "$NOCTALIA" > "$OUT/noctalia.log" 2>&1 &
  poll_for 10 "$NOCTALIA" msg settings-close > /dev/null 2>&1 || true
  wtype -s 3600000 &
  sleep 0.3

  locks "power menu" SuspendWithFlags menu_sleep
  locks "suspend" SuspendWithFlags "$NOCTALIA" msg session suspend
  locks "suspend-then-hibernate" SuspendThenHibernateWithFlags "$NOCTALIA" msg session suspend-then-hibernate
  locks "hibernate" HibernateWithFlags "$NOCTALIA" msg session hibernate
  ! grep -q "sleep hold budget nearly spent" "$OUT/andromeda.log" || fail "a lock came too late for its sleep"

  echo "lock_before_suspend = false" >> "$CONFIG"
  wait_for "the config did not reload" grep -q "config changed, reloading" "$OUT/noctalia.log"
  sleeps "setting off" SuspendWithFlags "$NOCTALIA" msg session suspend
  unlocked || fail "setting off: the session locked"
  echo PASS
'
