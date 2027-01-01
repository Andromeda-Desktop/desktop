#!/usr/bin/env bash
# Switch user on the login screen and the lock screen: the corner opens the list of everybody, a row of it switches.
# G1: the login screen shows who logs in there: not the last user, who is still logged in. G2: a logged-in person in
# the list is a switch; somebody else logs in here. G3: a login screen that was opened for somebody shows them.
# L1: the lock screen's corner only opens the list, with one person too; the list switches, scrolled too.
# Writes g*.png, l*.png, requests.jsonl, calls.txt and the logs to $OUT (default ./artifacts/switch-user-screens).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/switch-user-screens}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
measured_at_scale_1
# The corner is always there in the Centered layout; in Picture it comes with the password field.
printf '\n[lockscreen]\nlayout = "centered"\n' >> "$RUNTIME/home/.config/andromeda/shell/config.toml"
fail() { echo "FAIL: $*" >&2; run grim "$OUT/fail.png" 2> /dev/null || true; exit 1; }
export DBUS_SYSTEM_BUS_ADDRESS=$BUS_ADDRESS
POINTER=${POINTER:-$ROOT/compositor/build-debug/tests/pointer-client}
mock=
people() { # LIST: a new mock with these people
  [[ -z $mock ]] || { kill "$mock"; wait "$mock" 2> /dev/null || true; }
  : > "$OUT/calls.txt"
  MOCK_PEOPLE=$1 python3 "$ROOT/tests/e2e/mock_people.py" "$OUT/calls.txt" >> "$OUT/mock.log" 2>&1 &
  mock=$!
  wait_for "mock_people did not start" busctl --address="$BUS_ADDRESS" status org.andromeda.System1
}
tell() { busctl --address="$BUS_ADDRESS" call org.andromeda.System1 /org/andromeda/System1/People test.People "$@" > /dev/null; }
switched() { [[ $(tail -n 1 "$OUT/calls.txt") == "Switch $1" ]]; }
logs_in() { [[ $(grep '"create_session"' "$OUT/requests.jsonl" | tail -n 1) == *"\"$1\""* ]]; }
click() { run "$POINTER" 1280 720 move "$1" "$2" click 272 > /dev/null; }
# The corner is a pill of 48, 24 from the left and the bottom; the list over it has rows of 44.
corner() { click 48 672; }
row() { click 120 $((640 - 4 - $1 * 44 + ($2 - 1) * 44 + 22)); } # COUNT N: row N of COUNT

spawn wtype -s 3600000 > /dev/null 2>&1
spawn "$POINTER" 1280 720 move 640 300 pause 3600000 > /dev/null 2>&1

# ---- the login screen
people "asha:Asha+,dad:Dad,maya:Maya"
sock=$RUNTIME/greetd.sock
MOCK_SCENARIOS=$(printf 'plain,%.0s' {1..12}) python3 -I "$ROOT/tests/e2e/mock_greetd.py" "$sock" "$OUT/requests.jsonl" \
  > "$OUT/greetd.log" 2>&1 &
wait_for "the mock did not start" grep -q ready "$OUT/greetd.log"
mkdir -p "$RUNTIME/share/wayland-sessions" "$RUNTIME/greeter-state"
cp "$ROOT/compositor/data/andromeda.desktop" "$RUNTIME/share/wayland-sessions/"
echo asha > "$RUNTIME/greeter-state/last-user"
spawn env XDG_DATA_DIRS="$RUNTIME/share" ANDROMEDA_GREETER_STATE_DIR="$RUNTIME/greeter-state" GREETD_SOCK="$sock" \
  "$NOCTALIA" greeter > "$OUT/greeter.log" 2>&1
greeter=$!
wait_for "no first frame" grep -q 'first frame at' "$OUT/greeter.log"
# asha has no account here, so the first name is this machine's; the service's list then decides.
tell Want s dad
tell Come u 0
wait_for "G3: the login screen does not show whom it was opened for" logs_in dad
sleep 0.5
run grim "$OUT/g1.png"
echo "G3 pass: a login screen opened for somebody shows them"
corner
sleep 0.3
run grim "$OUT/g2.png"
row 2 1
wait_for "G2: a logged-in person in the list is no switch" switched asha
corner
sleep 0.3
row 2 2
wait_for "G2: somebody from the list does not log in here" logs_in maya
switched asha || fail "G2: somebody who has to log in was asked for as a switch"
echo "G2 pass: the list switches and logs in"
people "maya:Maya+,asha:Asha,dad:Dad"
tell Come u 0
wait_for "G1: the login screen still shows somebody who is logged in" logs_in asha
echo "G1 pass: the middle is for somebody who logs in here"
kill "$greeter"; wait "$greeter" 2> /dev/null || true

# ---- the lock screen
lock() { busctl --address="$BUS_ADDRESS" call org.andromeda.Lock1 /org/andromeda/Lock1 org.andromeda.Lock1 Lock s user > /dev/null; }
served() { busctl --address="$BUS_ADDRESS" status org.andromeda.Lock1 > /dev/null 2>&1; }
start_lock() {
  spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" "$NOCTALIA" lock > "$OUT/lock.log" 2>&1
  locker=$!
  wait_for "org.andromeda.Lock1 is not served" served
  lock
  sleep 1.5
}
people "asha:Asha+"
start_lock
corner
sleep 0.5
run grim "$OUT/l1.png"
[[ ! -s "$OUT/calls.txt" ]] || ! grep -q '^Switch' "$OUT/calls.txt" || fail "L1: the corner switches without the list"
# A lock screen that is still coming up on a slow computer misses the first click.
list_switches() { row 1 1; sleep 0.5; switched asha || { corner; sleep 0.3; return 1; }; }
wait_for "L1: the list of one person does not switch" list_switches
kill "$locker"; wait "$locker" 2> /dev/null || true
people "asha:Asha+,dad:Dad+,maya:Maya,nima:Nima,ravi:Ravi,sita:Sita,tara:Tara"
start_lock
list_opens() { corner; sleep 0.3; row 5 2; sleep 0.5; switched dad; }
wait_for "L1: the list does not switch" list_opens
corner
sleep 0.3
run grim "$OUT/l2.png"
run "$POINTER" 1280 720 move 120 520 axis vertical 200 > /dev/null
sleep 0.3
row 5 5
wait_for "L1: the scrolled list does not reach its end" switched tara
echo "L1 pass: the corner opens the list, and the list switches"
kill "$locker"; wait "$locker" 2> /dev/null || true
echo PASS
