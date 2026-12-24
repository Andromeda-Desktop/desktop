#!/usr/bin/env bash
# Rulebook 9.15 timer card on the lock screen: a timer counts there, and when it ends the card's "+1 min" and "Stop" answer
# it while the session stays locked, with no password. The same with the lock delegated to `andromeda-shell lock`, which
# reads the timers and answers them over org.andromeda.Shell1. Shots (counting, ended, more, process-counting,
# process-ended, process-more, process-stopped, and counting and ended in the other layouts) and steps.txt go to $OUT (default ./artifacts/lock-timer).
# Last, a session locked from the phone: the ended timer has the reason card's place, and the line under the password
# field still says why the password is needed (reason-ended).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-timer}
source "$(dirname "$0")/lib.sh"
KEYS=${KEYS:-$ROOT/compositor/build-debug/tests/pointer-client}
rm -rf "$OUT"
boot_headless 1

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
  # Counting on the lock screen, then ended, then both answers. $1 = the shots'"'"' prefix.
  answers() {
    msg timer-start 15s Tea > /dev/null
    lock
    sleep 2 # real time: the enter transition ends (the surface takes no input before) and the card paints
    is "Tea:running" || fail "$1: it is not counting: $(state)"
    grim "$OUT/$1counting.png"
    wait_for "$1: it did not end" is "Tea:done"
    settle_shell; sleep 1; grim "$OUT/$1ended.png"
    press_more
    wait_for "$1: +1 min did not start it again" is "Tea:running"
    settle_shell; sleep 1; grim "$OUT/$1more.png"
    msg timer-stop "$(msg timer-status | jq -r ".[0].id")" > /dev/null
    msg timer-start 1s Oven > /dev/null
    wait_for "$1: the second did not end" is "Oven:done"
    settle_shell; sleep 1
    press_stop
    wait_for "$1: Stop did not end it" is ""
    settle_shell; sleep 1; grim "$OUT/$1stopped.png"
    locked || fail "$1: an answer unlocked the session"
    step "${1:-in-process-}: counted, ended, +1 min and Stop answered while locked"
  }

  # A keyboard must exist before the lock surface maps, or the surface never receives keyboard focus.
  wtype -s 3600000 &
  sleep 0.3
  python3 "'"$ROOT"'/tests/e2e/mock_gaze.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  wait_for "the gaze mock did not start" busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status com.gundulabs.Gaze

  answers ""
  # The other layouts, with the name shown.
  set_lock() { "$NOCTALIA" msg config-set "lockscreen.$1" "\"$2\"" > /dev/null || fail "config-set $1 $2"; }
  set_lock notification_content shown
  for layout in split glance minimal centered; do
    set_lock layout "$layout"
    msg timer-start 5s Bread > /dev/null
    settle_shell; sleep 1; grim "$OUT/$layout-counting.png"
    wait_for "$layout: it did not end" is "Bread:done"
    settle_shell; sleep 1; grim "$OUT/$layout-ended.png"
    msg timer-stop "$(msg timer-status | jq -r ".[0].id")" > /dev/null
  done
  face_unlock "in process"

  # Delegated: the lock process draws the card from Shell1 and sends the answers there.
  "$NOCTALIA" lock > "$OUT/lock-process.log" 2>&1 &
  wait_for "the shell does not delegate to the lock process" grep -q "delegates every lock" "$OUT/noctalia.log"
  answers process-
  grep -q "lock requested (user)" "$OUT/lock-process.log" || fail "the lock process did not take the lock"

  # Negated: tesseract misreads light text on dark glass. The line under the field, below the card and the account.
  line_says() {
    grim -g "440,560 400x60" "$OUT/line.png"
    magick "$OUT/line.png" -colorspace Gray -negate -resize 300% png:- | tesseract - - --psm 6 2> /dev/null |
      tr -s "\n" " " | tee "$OUT/line.txt" | grep -qi "$1"
  }
  busctl --address="$DBUS_SESSION_BUS_ADDRESS" call org.andromeda.Shell1 /org/andromeda/Shell1 \
    org.andromeda.Shell1 LockFromPhone > /dev/null || fail "LockFromPhone failed"
  msg timer-start 1s Tea > /dev/null
  wait_for "phone lock: it did not end" is "Tea:done"
  wait_for "the ended timer hides why the password is needed: $(cat "$OUT/line.txt" 2> /dev/null)" line_says "locked from your phone"
  grim "$OUT/reason-ended.png"
  step "phone lock: the reason stays under the password field beside an ended timer"
'
cat "$OUT/steps.txt"
echo "PASS; artifacts: $OUT"
