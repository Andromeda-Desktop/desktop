#!/usr/bin/env bash
# Coming back after another user had the screen: what was playing is paused while they are there, and the island says so
# after the unlock, not on the lock screen. A short look with nothing stopped says nothing.
# Writes back.png, calls.txt, player-calls.txt and the logs to $OUT (default ./artifacts/switch-user-return).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/switch-user-return}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
printf '\n[lockscreen]\nenabled = true\nface = true\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
export E2E=$ROOT/tests/e2e
BEFORE_NOCTALIA='
  export MOCK_PEOPLE="asha:Asha+"
  python3 "$E2E/mock_people.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  python3 "$E2E/mock_gaze.py" "$OUT/gaze.txt" >> "$OUT/mock.log" 2>&1 &
  python3 "$E2E/mpris_test_player.py" "$OUT/player-calls.txt" >> "$OUT/mock.log" 2>&1 &
  poll_for 5 busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status org.andromeda.System1 > /dev/null 2>&1
  poll_for 5 busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" status com.gundulabs.Gaze > /dev/null 2>&1
'
with_noctalia '
  WAIT_S=10
  fail() { echo "FAIL: $*" >&2; grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
  msg() { "$NOCTALIA" msg "$@"; }
  sys() { busctl --address="$DBUS_SYSTEM_BUS_ADDRESS" "$@"; }
  come() { sys call org.andromeda.System1 /org/andromeda/System1/People test.People Come u "$1" > /dev/null; }
  locked() { msg status | grep -q "\"locked\": true"; }
  unlocked() { msg status | grep -q "\"locked\": false"; }
  verifying() { [[ $(grep -c "^VerifyStartFor" "$OUT/gaze.txt" 2> /dev/null || true) -ge 1 ]]; }
  island() { msg live-activity; }
  says() { [[ $(island) == *"$1"* ]]; }
  player() { grep -q "$1" "$OUT/player-calls.txt"; }
  # A keyboard must exist before the lock surface maps, or the surface never receives keyboard focus.
  wtype -s 3600000 &

  [[ $(msg session lock) == ok ]] || fail "lock refused"
  wait_for "it did not lock" locked
  come 4242
  wait_for "the music plays on while somebody else has the screen" player Pause
  come "$(id -u)"
  sleep 1
  says "is paused" && fail "the locked screen says what was playing"
  : > "$OUT/gaze.txt"
  wtype -k Return
  wait_for "a key press did not arm face unlock" verifying
  sys call com.gundulabs.Gaze /com/gundulabs/Gaze dsk.test.Gaze Finish sssb verify-match usable usable true > /dev/null
  wait_for "the match did not unlock" unlocked
  wait_for "the island does not say what stopped: $(island)" says "Desk Session is paused"
  settle_shell; sleep 1; grim "$OUT/back.png"
  # Nothing plays, and only a moment: nothing to say.
  sleep 13 # the island lets go
  come 4242; sleep 0.5; come "$(id -u)"; sleep 1
  says away && fail "a short look is reported"
  echo PASS
'
