#!/usr/bin/env bash
# A ringing call that the phone lets this desktop take has Silence, Decline and Answer on the card under the clock and,
# on the card of live things, Decline and Answer; a call it does not let the desktop take keeps Silence and Decline and
# says where to answer. Each button must reach the phone with its own word. The phone is tests/e2e/fake_link_daemon.py.
# Shots for the eye go to $OUT.
set -euo pipefail
OUT=$(realpath -m "${OUT:-$PWD/artifacts/answer-call}")
source "$(dirname "$0")/lib.sh"
boot_headless 1
printf '\n[weather]\nenabled = false\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
export ROOT RUNTIME

with_noctalia '
  WAIT_S=10
  fail() { echo "FAIL: $*"; "$NOCTALIA" msg live-activity; "$NOCTALIA" msg live-card; exit 1; }
  mkfifo "$RUNTIME/phone"
  python3 -u "$ROOT/tests/e2e/fake_link_daemon.py" < "$RUNTIME/phone" > "$OUT/link.log" 2>&1 &
  exec 9> "$RUNTIME/phone"
  wait_for "the phone did not start" grep -q "^READY" "$OUT/link.log"
  call() { echo "e2e-phone|$1|+977 1|Maya Rai||${2:-}" >&9; }
  activity() { [[ $("$NOCTALIA" msg live-activity) == $1 ]]; }
  card() { [[ $("$NOCTALIA" msg live-card) == $1 ]]; }
  press() { # BUTTON WORD
    [[ $("$NOCTALIA" msg live-activity-action "$1") == ok ]] || fail "no $1 button"
    wait_for "the $1 button did not reach the phone as $2" grep -q "^CALL e2e-phone $2$" "$OUT/link.log"
  }

  # One ring, maybe before the shell has read the name of the phone: that name still has to arrive on the card.
  call ringing
  wait_for "the call did not reach the bar" activity "Maya Rai|Answer on Pixel E2E|bell-off|phone-off"
  sleep 1 # real time: the card springs open
  grim -g "240,0 800x160" "$OUT/ringing.png"
  [[ $("$NOCTALIA" msg live-activity-action third) == error* ]] || fail "a third button on a call to answer on the phone"

  call ringing answer
  wait_for "the call cannot be answered here" activity "Maya Rai|Incoming call|phone-off|phone|bell-off"
  sleep 1
  grim -g "240,0 800x160" "$OUT/answer.png"
  press third mute
  press secondary decline
  press primary answer
  "$NOCTALIA" msg panel-toggle live > /dev/null
  wait_for "the card of live things has no Decline and Answer" card "Maya Rai|Incoming call|phone-off|phone*"
  settle_shell
  grim -g "240,0 800x400" "$OUT/live-card.png"
  "$NOCTALIA" msg panel-toggle live > /dev/null

  call active
  wait_for "the answered call has no End" activity "Maya Rai*||phone-off"
  call ended
  wait_for "the call did not end" activity none
'
echo "ok answer_call"
