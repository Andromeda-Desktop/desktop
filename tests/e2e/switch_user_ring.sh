#!/usr/bin/env bash
# A timer of somebody in the background: System1's Rang shows whose it is, once, with a button that switches to them;
# and a timer that ends while this user is in the background asks System1 to ring instead.
# Writes ring.png, calls.txt and the logs to $OUT (default ./artifacts/switch-user-ring).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/switch-user-ring}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
export E2E=$ROOT/tests/e2e
BEFORE_NOCTALIA='
  export MOCK_PEOPLE="asha:Asha+"
  python3 "$E2E/mock_people.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  poll_for 5 busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status org.andromeda.System1 > /dev/null 2>&1
'
with_noctalia '
  WAIT_S=10
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  people() { busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call org.andromeda.System1 /org/andromeda/System1/People test.People "$@" > /dev/null; }
  called() { grep -qx "$1" "$OUT/calls.txt"; }

  # The mock numbers the others from 1001.
  people Ringing us 1001 Asha
  people Ringing us 1001 Asha
  settle_shell; sleep 1; grim "$OUT/ring.png"
  [[ $(msg notification-action-latest switch) == ok ]] || fail "no notification with a switch"
  wait_for "its button does not switch" called "Switch asha"
  [[ $(msg notification-action-latest switch) != ok ]] || fail "one timer made two notifications"

  people Come u 4242
  sleep 0.5
  msg timer-start 1s Tea > /dev/null
  wait_for "a timer in the background does not ring at the screen" called "Ring timer"
  echo PASS
'
