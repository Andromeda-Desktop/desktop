#!/usr/bin/env bash
# Rulebook 9.15 timer card on the lock screen: a timer counts there, and when it ends the card's "+1 min" and "Stop" answer
# it while the session stays locked, with no password. The same with the lock delegated to `andromeda-shell lock`, which
# reads the timers and answers them over org.andromeda.Shell1. One that ends with the screen off turns it on.
# steps.txt goes to $OUT (default ./artifacts/lock-timer).
# No shots: a capture is black while the session is locked. The lock_timer_card and lock_reason_hint tests check the look.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-timer}
source "$(dirname "$0")/lib.sh"
KEYS=${KEYS:-$ROOT/compositor/build-debug/tests/pointer-client}
rm -rf "$OUT"
boot_headless 1
# The card's buttons are pressed where the Centered layout has them.
printf '\n[lockscreen]\nlayout = "centered"\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

export ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  KEYS='"$KEYS"'
  WAIT_S=25
  fail() { echo "FAIL: $*" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  step() { printf "%s\n" "$*" >> "$OUT/steps.txt"; }
  state() { msg timer-status | jq -r "map(.name + \":\" + .state) | join(\",\")"; }
  is() { [[ $(state) == "$1" ]]; }
  locked() { msg status | grep -q "\"locked\": true"; }
  lock() { [[ $(msg session lock) == ok ]] || fail "lock refused"; wait_for "did not lock" locked; }
  gaze() { busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call com.gundulabs.Gaze "$@" > /dev/null; }
  dark() { "$ANDROMEDA" outputs --json | jq -e "all(.[]; .powered | not)" > /dev/null; }
  lit() { "$ANDROMEDA" outputs --json | jq -e "all(.[]; .powered)" > /dev/null; }
  unlocked() { msg status | grep -q "\"locked\": false"; }
  verifying() { [[ $(grep -c "^VerifyStartFor" "$OUT/calls.txt" 2> /dev/null || true) -ge 1 ]]; }
  face_unlock() {
    : > "$OUT/calls.txt"
    wtype -k Return # face on request: Enter with an empty field starts one scan
    wait_for "$1: a key press did not arm face unlock" verifying
    gaze /com/gundulabs/Gaze dsk.test.Gaze Finish sssb verify-match usable usable true
    wait_for "$1: verify-match did not unlock" unlocked
  }
  # The two buttons of the card at 1280 x 720, scale 1, Centered (card bottom 32 above the avatar).
  # The pause: the pointer is new to the lock surface, which has to bind it before a press can arrive.
  press_stop() { "$KEYS" 1280 720 move 546 340 pause 1000 click 272 > /dev/null; }
  press_more() { "$KEYS" 1280 720 move 734 340 pause 1000 click 272 > /dev/null; }
  # Counting on the lock screen, then ended, then both answers. $1 = which lock, for the messages.
  answers() {
    msg timer-start 15s Tea > /dev/null
    lock
    sleep 2 # real time: the enter transition ends (the surface takes no input before)
    is "Tea:running" || fail "$1: it is not counting: $(state)"
    wait_for "$1: it did not end" is "Tea:done"
    settle_shell; sleep 1
    press_more
    wait_for "$1: +1 min did not start it again" is "Tea:running"
    msg timer-stop "$(msg timer-status | jq -r ".[0].id")" > /dev/null
    msg timer-start 1s Oven > /dev/null
    wait_for "$1: the second did not end" is "Oven:done"
    settle_shell; sleep 1
    press_stop
    wait_for "$1: Stop did not end it" is ""
    locked || fail "$1: an answer unlocked the session"
    step "${1:-in-process-}: counted, ended, +1 min and Stop answered while locked"
    # The same with the screen off, the way it is after some minutes alone.
    msg dpms-off > /dev/null
    wait_for "$1: the screen did not turn off" dark
    msg timer-start 2s Rice > /dev/null
    sleep 1; dark || fail "$1: a timer that counts turned the screen on"
    wait_for "$1: the third did not end" is "Rice:done"
    wait_for "$1: it rings with the screen off" lit
    settle_shell; sleep 1
    press_stop
    wait_for "$1: Stop did not end the third" is ""
    locked || fail "$1: the last answer unlocked the session"
    step "${1:-in-process-}: turned the screen on when it ended"
  }

  # A keyboard must exist before the lock surface maps, or the surface never receives keyboard focus.
  wtype -s 3600000 &
  sleep 0.3
  python3 "'"$ROOT"'/tests/e2e/mock_gaze.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  wait_for "the gaze mock did not start" busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status com.gundulabs.Gaze

  answers ""
  face_unlock "in process"

  # Delegated: the lock process draws the card from Shell1 and sends the answers there.
  "$NOCTALIA" lock > "$OUT/lock-process.log" 2>&1 &
  wait_for "the shell does not delegate to the lock process" grep -q "delegates every lock" "$OUT/noctalia.log"
  answers process-
  grep -q "lock requested (user)" "$OUT/lock-process.log" || fail "the lock process did not take the lock"
'
cat "$OUT/steps.txt"
echo "PASS; artifacts: $OUT"
