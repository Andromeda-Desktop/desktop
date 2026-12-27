#!/usr/bin/env bash
# The way an alarm wakes a computer that sleeps, with the real andromeda-system and a logind that only writes down what
# it is asked (system/tests/mock_login1.py): System1 gets the time of the next alarm, a closed lid does not end the ring,
# and a computer that woke for an alarm nobody answered goes back to sleep. No machine sleeps here, so the hardware clock
# and its wake need a real computer. Takes two to three minutes: an alarm has no seconds. steps.txt goes to $OUT (default
# ./artifacts/alarm_wake).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/alarm_wake}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
SLEEP_ON_TEST_BUS=1 boot_headless 1

export ANDROMEDA_LOG_LEVEL=debug
BEFORE_NOCTALIA='
  : > "$OUT/inhibitors"
  python3 "'"$ROOT"'/system/tests/mock_login1.py" "$OUT/login1.log" "$OUT/inhibitors" > "$OUT/login1.out" 2>&1 &
  poll_for 10 busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status org.freedesktop.login1 > /dev/null 2>&1
  start_andromeda_system
'
export BEFORE_NOCTALIA
with_noctalia '
  WAIT_S=75
  fail() { echo "FAIL: $* ($(state))" >&2; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  step() { printf "%s\n" "$*" >> "$OUT/steps.txt"; }
  state() { msg alarm-status | jq -r "map(.name + \":\" + .state) | join(\",\")"; }
  is() { [[ $(state) == "$1" ]]; }
  alarms() { busctl --address="$DBUS_SESSION_BUS_ADDRESS" call org.andromeda.Shell1 /org/andromeda/Alarms1 org.andromeda.Alarms1 "$@"; }
  wakes() { [[ $(alarms Wakes) == "b true" ]]; }
  # The seconds until System1 wakes the computer, from the timer that the kernel lists in its fdinfo; none = no timer.
  timer() { sed -n "s/^it_value: (\([0-9]*\),.*/\1/p" /proc/"$system"/fdinfo/* 2> /dev/null; }
  wakes_in() { local t; t=$(timer); [[ -n $t ]] && ((t >= $1 - 2 && t <= $1 + 1)); }
  no_timer() { [[ -z $(timer) ]]; }
  sleeps() { busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call org.freedesktop.login1 /org/freedesktop/login1 test.Login1 Sleep b "$1" > /dev/null; }
  lid() { [[ $(tail -n1 "$OUT/login1.log.lid" 2> /dev/null) == "$1" ]]; }
  suspends() { grep -c SuspendWithFlags "$OUT/login1.log" || true; }
  slept_again() { [[ $(suspends) == 1 ]]; }
  # The seconds until a clock time: tomorrow when it has passed today, as "+3 hours" has from nine in the evening on. Up
  # to an hour ago is still today: the near alarm rings while it is asked for.
  until_minute() { local s=$(($(date -d "$1" +%s) - $(date +%s))); echo $((s < -3600 ? s + 86400 : s)); }

  wait_for "alarms do not wake this computer" wakes
  no_timer || fail "a wake timer without an alarm"
  # One far away, then one before it: System1 has the earlier one, 15 s early.
  far=$(date -d "+3 hours" +%H:%M)
  alarms Set s "{\"time\": \"$far\", \"name\": \"Far\"}" > /dev/null
  wait_for "System1 does not know the far alarm" eval "wakes_in \$((\$(until_minute $far) - 15))"
  # More than a minute away: a closer one keeps the computer awake from the start.
  (($(date +%-S) < 50)) || sleep 11
  near=$(date -d "+2 minutes" +%H:%M)
  alarms Set s "{\"time\": \"$near\", \"name\": \"Near\", \"snooze\": 5}" > /dev/null
  wait_for "System1 does not know the near alarm" eval "wakes_in \$((\$(until_minute $near) - 15))"
  (($(until_minute "$near") <= 60)) || [[ ! -e $OUT/login1.log.lid ]] || fail "the lid was held long before the alarm"
  step "System1 wakes for the next alarm"

  # The sleep of this logind stops nothing, so the shell sees the last minute as a computer that is awake does: a closed
  # lid does not count, and once the early wake has passed System1 has the time itself, or a sleep in the last seconds
  # had no wake. Awake again just before it, the lid stays held until the alarm is over.
  # Locked, as a computer that sleeps is: an app that keeps the screen on (the mock has one) does not count there.
  [[ $(msg session lock) == ok ]] || fail "lock refused"
  wait_for "did not lock" eval "msg status | grep -q \"\\\"locked\\\": true\""
  sleeps true
  while (($(until_minute "$near") > 12)); do sleep 0.5; done
  wait_for "the lid is not held in the last minute" lid held
  wait_for "System1 has no wake in the last seconds" eval "wakes_in \$((\$(until_minute $near)))"
  sleeps false
  wait_for "the lid is not held after the wake" lid held
  is "Near:waiting,Far:waiting" || is "Far:waiting,Near:waiting" || fail "the lid was held only when it rang"
  wait_for "it did not ring" eval "[[ \$(state) == *Near:ringing* ]]"
  lid held || fail "the lid went free while it rings"
  # A snooze lets the lid close; the computer wakes again for the end of it, and nobody was here, but it stays up.
  alarms Snooze u 2 > /dev/null
  wait_for "the lid is still held in the snooze" lid free
  wait_for "System1 does not know the end of the snooze" wakes_in 285
  [[ $(suspends) == 0 ]] || fail "it went to sleep in the snooze"
  step "it rang with the lid held, and snoozed"

  # Over, and nobody touched the computer: back to sleep, with the far alarm next.
  alarms Stop u 2 > /dev/null
  wait_for "it did not go back to sleep" slept_again
  wait_for "System1 does not know the far alarm any more" eval "wakes_in \$((\$(until_minute $far) - 15))"
  alarms Remove u 1 > /dev/null
  wait_for "a wake timer without an alarm that is on" no_timer
  step "it went back to sleep"
'
cat "$OUT/steps.txt"
echo "PASS; artifacts: $OUT"
