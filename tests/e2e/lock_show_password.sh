#!/usr/bin/env bash
# Hold to show the password on the lock screen (rulebook 9.15), told by the shell's log: a capture is black while locked.
# P1: Tab reaches the button in the field; Return shows the password while it is down and hides it when it comes up, and
# never sends it. P2: a letter still goes to the password, and a held button hides it by itself after 8 s. P3: a mouse
# button shows it until it comes up. P4: sleep hides it. P5: a face match while the button is held unlocks, and the lock
# screen draws a frame without the password first. Writes noctalia.log, andromeda.log and mock.log to $OUT (default
# ./artifacts/lock-show-password).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/lock-show-password}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
SLEEP_ON_TEST_BUS=1 boot_headless 1
printf '\n[lockscreen]\nlayout = "picture"\nface = true\nface_on_request = false\nfingerprint = false\n' \
  >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
MOCK="$(cd "$(dirname "$0")" && pwd)/mock_gaze.py"

KEYS=${KEYS:-$ROOT/compositor/build-debug/tests/pointer-client}

with_noctalia '
  KEYS='"$KEYS"'
  fail() { echo "FAIL: $*" >&2; grep -a "password\|lock" "$OUT/noctalia.log" | tail -20 >&2 || true; exit 1; }
  msg() { "$NOCTALIA" msg "$@" 2>&1 || true; }
  gaze() { busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" call com.gundulabs.Gaze "$@" > /dev/null; }
  locked() { msg status | grep -q "\"locked\": true"; }
  unlocked() { msg status | grep -q "\"locked\": false"; }
  count() { grep -ac "$1" "$OUT/noctalia.log" || true; }
  shown() { [[ $(count "drawn with the password") -ge $1 ]]; }
  hidden() { [[ $(count "password hidden again") -ge $1 && $(count "drawn without the password") -ge $1 ]]; }
  WAIT_S=5
  kill %1; wait %1 2> /dev/null || true
  python3 '"$MOCK"' "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  wait_for "the mock did not start" busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status com.gundulabs.Gaze > /dev/null 2>&1
  "$NOCTALIA" > "$OUT/noctalia.log" 2>&1 &
  poll_for 10 "$NOCTALIA" msg settings-close > /dev/null 2>&1 || true
  wait_for "no verbose log" busctl --user call dev.andromeda.Debug /dev/andromeda/Debug dev.andromeda.Debug \
    SetVerboseLogs b true > /dev/null
  wtype -s 3600000 &
  sleep 0.3
  [[ $(msg session lock) == ok ]] || fail "lock refused"
  wait_for "did not lock" locked
  WAIT_S=10 wait_for "the lock screen is not up" grep -aq "lock surface ready for sleep" "$OUT/noctalia.log"
  sleep 0.5 # real time: it takes keys once its transition ended

  wtype "not the password" -k Tab -s 300 -P Return -s 1500 -p Return &
  wait_for "P1: Return on the button did not show the password" shown 1
  wait_for "P1: letting go did not hide it" hidden 1
  sleep 0.5
  [[ $(count "authenticating user") == 0 ]] || fail "P1: Return on the button sent the password"
  locked || fail "P1: not locked any more"
  echo "P1 pass: shown while Return is down, and not sent"

  wtype x -k Tab -s 300 -P space -s 12000 -p space &
  wait_for "P2: the button did not show it again" shown 2
  sleep 6
  [[ $(count "password hidden again") == 1 ]] || fail "P2: hidden too early"
  wait_for "P2: a held button showed it without end" hidden 2
  echo "P2 pass: a held button stops after 8 s"

  # Where the button stands on the 1280x720 screen, in the field at the foot.
  "$KEYS" 1280 720 move 749 586 press 272 pause 1500 release 272 > /dev/null &
  wait_for "P3: a mouse button did not show it" shown 3
  wait_for "P3: letting go of the mouse did not hide it" hidden 3
  echo "P3 pass: shown while the mouse button is down"

  wtype -k Tab -s 300 -P Return -s 6000 -p Return &
  wait_for "P4: Return did not show it" shown 4
  gaze /org/freedesktop/login1 dsk.test.Gaze Sleep b true
  wait_for "P4: sleep did not hide it" hidden 4
  : > "$OUT/calls.txt"
  gaze /org/freedesktop/login1 dsk.test.Gaze Sleep b false
  echo "P4 pass: hidden before sleep"
  sleep 6.5 # real time: the key above comes up

  wtype y -k Tab -s 300 -P Return -s 4000 -p Return &
  wait_for "P5: Return did not show it" shown 5
  wait_for "P5: face unlock does not look" grep -q "^VerifyStartFor" "$OUT/calls.txt"
  gaze /com/gundulabs/Gaze dsk.test.Gaze Finish sssb verify-match usable usable true
  wait_for "P5: a face match did not unlock" unlocked
  last=$(grep -an "drawn without the password" "$OUT/noctalia.log" | tail -1 | cut -d: -f1)
  done_at=$(grep -an "session unlock requested" "$OUT/noctalia.log" | tail -1 | cut -d: -f1)
  hidden 5 && ((last < done_at)) || fail "P5: unlocked with the password on the last frame"
  echo "P5 pass: the last frame before the desktop has no password"
  echo PASS
'
