#!/usr/bin/env bash
# A timer of somebody in the background: System1's Rang shows whose it is, once, with a button that switches to them;
# and a timer that ends while this user is in the background asks System1 to ring instead.
# At a login screen, which has the sound cards then, the login screen rings and says whose timer it is, until a key is
# pressed, and not while it is behind a session.
# Writes ring.png, greeter.png, played.txt, calls.txt and the logs to $OUT (default ./artifacts/switch-user-ring).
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

  wait_for "the shell does not ask who else is here" grep -qx List "$OUT/mock.log"
  settle_shell # a ring while the shell is still starting shows nothing
  # The mock numbers the others from 4001.
  people Ringing us 4001 Asha
  people Ringing us 4001 Asha
  settle_shell; sleep 1; grim "$OUT/ring.png"
  [[ $(msg notification-action-latest switch) == ok ]] || fail "no notification with a switch"
  wait_for "its button does not switch" called "Switch asha"
  [[ $(msg notification-action-latest switch) != ok ]] || fail "one timer made two notifications"

  people Come u 4242
  sleep 0.5
  msg timer-start 1s Tea > /dev/null
  wait_for "a timer in the background does not ring at the screen" called "Ring timer"
  echo "pass: in the background it rings at the screen"
'

# ---- the login screen, with a pw-play that only takes notes
fail() { echo "FAIL: $*" >&2; run grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
people() { busctl --address="$BUS_ADDRESS" call org.andromeda.System1 /org/andromeda/System1/People test.People "$@" > /dev/null; }
mkdir -p "$RUNTIME/bin" "$RUNTIME/greeter-state" "$RUNTIME/share/wayland-sessions" "$RUNTIME/share/sounds/freedesktop/stereo"
cp "$ROOT/compositor/data/andromeda.desktop" "$RUNTIME/share/wayland-sessions/"
touch "$RUNTIME/share/sounds/freedesktop/stereo/alarm-clock-elapsed.oga"
printf '#!/bin/sh\necho "$PIPEWIRE_RUNTIME_DIR $1" >> "%s"\n' "$OUT/played.txt" > "$RUNTIME/bin/pw-play"
chmod +x "$RUNTIME/bin/pw-play"
: > "$OUT/played.txt"
export DBUS_SYSTEM_BUS_ADDRESS=$BUS_ADDRESS
WAIT_S=10
wait_gone() { ! busctl --address="$BUS_ADDRESS" status org.andromeda.System1 > /dev/null 2>&1; }
wait_for "the first mock is still there" wait_gone
MOCK_PEOPLE="asha:Asha+" python3 "$ROOT/tests/e2e/mock_people.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
wait_for "mock_people did not start" busctl --address="$BUS_ADDRESS" status org.andromeda.System1
sock=$RUNTIME/greetd.sock
MOCK_SCENARIOS=plain,plain python3 -I "$ROOT/tests/e2e/mock_greetd.py" "$sock" "$OUT/requests.jsonl" > "$OUT/greetd.log" 2>&1 &
wait_for "mock_greetd did not start" grep -q ready "$OUT/greetd.log"
run wtype -s 3600000 > /dev/null 2>&1 &
run env PATH="$RUNTIME/bin:$PATH" XDG_DATA_DIRS="$RUNTIME/share" ANDROMEDA_GREETER_STATE_DIR="$RUNTIME/greeter-state" \
  GREETD_SOCK="$sock" "$NOCTALIA" greeter --user "$USER" > "$OUT/greeter.log" 2>&1 &
wait_for "no login screen" grep -q "first frame at" "$OUT/greeter.log"
plays() { [[ $(wc -l < "$OUT/played.txt") -ge $1 ]]; }
people Come u 4001
people Ringing us 4001 Asha
sleep 1
plays 1 && fail "a login screen behind a session rang"
people Come u 0
people Ringing us 4001 Asha
wait_for "the login screen makes no sound" plays 1
grep -qx "/run/user/$(id -u) $RUNTIME/share/sounds/freedesktop/stereo/alarm-clock-elapsed.oga" "$OUT/played.txt" \
  || fail "it played something else: $(cat "$OUT/played.txt")"
sleep 1; run grim "$OUT/greeter.png"
people Ringing us 4001 Asha
wait_for "it rings only once" plays 2
run wtype -k Shift_L
sleep 1
people Ringing us 4001 Asha
sleep 1
plays 3 && fail "a key does not silence it"
echo PASS
