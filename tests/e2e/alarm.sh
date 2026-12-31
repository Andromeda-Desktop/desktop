#!/usr/bin/env bash
# Alarms end to end: one set over org.andromeda.Alarms1 (what the Time app uses) rings at its minute with a notification
# that stays, rings on after the shell was killed, snoozes, and is answered on the lock screen without a password, in the
# shell's own lock and in `andromeda-shell lock`. Takes four minutes: an alarm has no seconds. Shots (ringing, again) and
# steps.txt go to $OUT (default ./artifacts/alarm). None of the lock screen: a capture is black while it is locked.
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/alarm}
source "$(dirname "$0")/lib.sh"
KEYS=${KEYS:-$ROOT/compositor/build-debug/tests/pointer-client}
rm -rf "$OUT"
boot_headless 1
# The card's buttons are pressed where the Centered layout has them.
printf '\n[lockscreen]\nlayout = "centered"\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"

export ANDROMEDA_LOG_LEVEL=debug
with_noctalia '
  KEYS='"$KEYS"'
  WAIT_S=75
  fail() { echo "FAIL: $* ($(state))" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  step() { printf "%s\n" "$*" >> "$OUT/steps.txt"; }
  state() { msg alarm-status | jq -r "map(.name + \":\" + .state + \":\" + (.on | tostring)) | join(\",\")"; }
  is() { [[ $(state) == "$1" ]]; }
  alarms() { busctl --address="$DBUS_SESSION_BUS_ADDRESS" call org.andromeda.Shell1 /org/andromeda/Alarms1 org.andromeda.Alarms1 "$@"; }
  shown() { "$ANDROMEDA" layers --json | jq -e "[.. | objects | select(.namespace? == \"andromeda-live-activity\" and .mapped == true)] | length > 0" > /dev/null; }
  # The next full minute that is not about to begin.
  soon() { if (($(date +%-S) > 50)); then date -d "+2 minutes" +%H:%M; else date -d "+1 minute" +%H:%M; fi; }
  locked() { msg status | grep -q "\"locked\": true"; }
  unlocked() { msg status | grep -q "\"locked\": false"; }
  lock() { [[ $(msg session lock) == ok ]] || fail "lock refused"; wait_for "did not lock" locked; sleep 2; }
  gaze() { busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call com.gundulabs.Gaze "$@" > /dev/null; }
  verifying() { [[ $(grep -c "^VerifyStartFor" "$OUT/calls.txt" 2> /dev/null || true) -ge 1 ]]; }
  face_unlock() {
    : > "$OUT/calls.txt"
    wtype -k Return # face on request: Enter with an empty field starts one scan
    wait_for "a key press did not arm face unlock" verifying
    gaze /com/gundulabs/Gaze dsk.test.Gaze Finish sssb verify-match usable usable true
    wait_for "verify-match did not unlock" unlocked
  }
  # The two buttons of the card at 1280 x 720, scale 1, Centered (card bottom 32 above the avatar), as lock_timer.sh.
  # The pause: the pointer is new to the lock surface, which has to bind it before a press can arrive.
  press_stop() { "$KEYS" 1280 720 move 546 340 pause 1000 click 272 > /dev/null; }
  press_snooze() { "$KEYS" 1280 720 move 734 340 pause 1000 click 272 > /dev/null; }

  # A keyboard must exist before the lock surface maps, or the surface never receives keyboard focus.
  wtype -s 3600000 &
  sleep 0.3
  python3 "'"$ROOT"'/tests/e2e/mock_gaze.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  wait_for "the gaze mock did not start" busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status com.gundulabs.Gaze

  # Settings, as the Time app sends them, and what makes no alarm.
  alarms Set s "{\"time\": \"6:30\", \"days\": [\"mon\", \"fri\"], \"name\": \"Work\"}" > /dev/null
  [[ $(msg alarm-status | jq -c ".[0] | [.time, .days, .snooze, .on]") == "[\"06:30\",[\"mon\",\"fri\"],9,true]" ]] || fail "wrong settings"
  if alarms Set s "{\"time\": \"26:30\"}" 2> /dev/null; then fail "took a bad time"; fi
  if alarms Snooze u 1 2> /dev/null; then fail "snoozed an alarm that does not ring"; fi
  alarms Remove u 1 > /dev/null
  is "" || fail "not deleted"
  step "set, refused and deleted"

  # It rings at its minute and stays.
  alarms Set s "{\"time\": \"$(soon)\", \"name\": \"Wake\", \"snooze\": 1}" > /dev/null
  is "Wake:waiting:true" || fail "not set"
  wait_for "it did not ring" is "Wake:ringing:true"
  wait_for "nothing shows" shown
  settle_shell; sleep 1; grim "$OUT/ringing.png"
  # Killed while it rings: it rings on.
  kill -KILL %1; wait %1 2> /dev/null || true
  "$NOCTALIA" > "$OUT/noctalia-again.log" 2>&1 &
  wait_for "it did not ring on" is "Wake:ringing:true"
  wait_for "nothing shows after the restart" shown
  settle_shell; sleep 1; grim "$OUT/again.png"
  msg notification-action-latest snooze > /dev/null
  wait_for "Snooze did not answer it" is "Wake:snoozed:true"
  step "rang, rang on after a crash, snoozed"

  # The snooze ends on the lock screen with the screen off: it turns on, and the card snoozes the alarm once more.
  lock
  dark() { "$ANDROMEDA" outputs --json | jq -e "all(.[]; .powered | not)" > /dev/null; }
  lit() { "$ANDROMEDA" outputs --json | jq -e "all(.[]; .powered)" > /dev/null; }
  msg dpms-off > /dev/null
  wait_for "the screen did not turn off" dark
  wait_for "it did not ring again" is "Wake:ringing:true"
  wait_for "the alarm rings with the screen off" lit
  settle_shell; sleep 1
  press_snooze
  wait_for "Snooze on the lock screen did not answer it" is "Wake:snoozed:true"
  locked || fail "an answer unlocked the session"
  step "turned the screen on, rang and snoozed while locked"
  face_unlock

  # Delegated: the lock process draws the card from Shell1 and sends the answer there.
  "$NOCTALIA" lock > "$OUT/lock-process.log" 2>&1 &
  wait_for "the shell does not delegate to the lock process" grep -q "delegates every lock" "$OUT/noctalia-again.log"
  lock
  wait_for "it did not ring for the lock process" is "Wake:ringing:true"
  settle_shell; sleep 1
  press_stop
  # Without days it was for one time.
  wait_for "Stop on the lock screen did not answer it" is "Wake:waiting:false"
  locked || fail "an answer unlocked the session"
  grep -q "lock requested (user)" "$OUT/lock-process.log" || fail "the lock process did not take the lock"
  step "rang and stopped in the lock process"
'
cat "$OUT/steps.txt"
echo "PASS; artifacts: $OUT"
