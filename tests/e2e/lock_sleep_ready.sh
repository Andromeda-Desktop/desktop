#!/usr/bin/env bash
# A private login1 PrepareForSleep on an unlocked session presents the lock and releases the compositor's sleep
# inhibitor within 700 ms, without waiting 1.5 s for its UI entrance or taking the deadline/blank fallback.
# Writes andromeda.log, noctalia.log and mock.log to $OUT (default ./artifacts/lock-sleep-ready).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-sleep-ready}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
SLEEP_ON_TEST_BUS=1 boot_headless 1

MOCK="$(cd "$(dirname "$0")" && pwd)/mock_gaze.py"
with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  WAIT_S=5
  mock_call() {
    busctl --timeout=2s --address="$DBUS_SYSTEM_BUS_ADDRESS" call com.gundulabs.Gaze /org/freedesktop/login1 dsk.test.Gaze "$@"
  }
  compositor_holds_sleep() { [[ $(mock_call HasSleepDelay) == "b true" ]]; }
  compositor_logged() { grep -q "$1" "$OUT/andromeda.log"; }
  mock_released() { grep -qE "^observed sleep inhibitor released: [0-9]+ us$" "$OUT/mock.log"; }

  kill %1; wait %1 2> /dev/null || true
  python3 '"$MOCK"' "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  wait_for "the mock did not start" busctl --timeout=2s --address="$DBUS_SYSTEM_BUS_ADDRESS" status org.freedesktop.login1 \
    > /dev/null 2>&1
  ANDROMEDA_LOG_LEVEL=debug "$NOCTALIA" > "$OUT/noctalia.log" 2>&1 &
  poll_for 10 "$NOCTALIA" msg settings-close > /dev/null 2>&1 || true
  wtype -s 3600000 &
  sleep 0.3

  wait_for "compositor never held the mock sleep inhibitor" compositor_holds_sleep
  [[ $(mock_call StartObservedSleep) == "b true" ]] || fail "mock could not start an observed sleep"
  wait_for "sleep did not request lock" compositor_logged "session lock requested"
  wait_for "compositor did not confirm the lock" compositor_logged "session is locked"
  wait_for "compositor did not declare readiness" compositor_logged "ready for sleep"
  wait_for "mock login1 never observed release of the sleep inhibitor" mock_released

  requested=$(grep -n -m1 "session lock requested" "$OUT/andromeda.log")
  presented=$(grep -n -m1 "session is locked" "$OUT/andromeda.log")
  ready=$(grep -n -m1 "ready for sleep" "$OUT/andromeda.log")
  (( ${requested%%:*} < ${presented%%:*} && ${presented%%:*} < ${ready%%:*} )) \
    || fail "sleep readiness did not follow the lock request and presentation"
  if grep -Ei "sleep hold budget nearly spent|session lock present deadline unavailable|lock surfaces were not ready|presented no lock frame|using .*secure blank|locking behind the blank" "$OUT/andromeda.log"; then
    fail "compositor took the lock deadline or secure blank fallback"
  fi
  us=$(sed -nE "s/^observed sleep inhibitor released: ([0-9]+) us$/\1/p" "$OUT/mock.log")
  echo "PrepareForSleep -> inhibitor released: ${us} us (normal lock presentation)"
  (( us < 700000 )) || fail "the suspend waited ${us} us for the lock"
  echo PASS
'
