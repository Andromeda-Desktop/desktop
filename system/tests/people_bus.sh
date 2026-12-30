#!/usr/bin/env bash
# Switch user (people.rs) against mock_seat.py on a private bus: no session is ever open when greetd is asked, a session
# that does not lock keeps the screen, only the person at the screen may switch, and a session left without the service
# is locked too.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BIN=${ANDROMEDA_SYSTEM:-$ROOT/system/target/debug/andromeda-system}
OUT=$(mktemp -d /var/tmp/people.XXXXXX)
PIDS=()
cleanup() {
  for pid in "${PIDS[@]}"; do kill "$pid" 2>/dev/null || true; done
  wait 2>/dev/null || true
  rm -rf "$OUT"
}
trap cleanup EXIT
fail() { echo "FAIL: $*" >&2; tail -n 30 "$OUT/daemon.log" "$OUT/seat.log" "$OUT/seat.out" >&2; exit 1; }
until_ok() {
  for _ in $(seq 60); do
    "$@" >/dev/null 2>&1 && return 0
    read -rt 0.1 <> <(:) || true
  done
  fail "never true: $*"
}
dbus-daemon --session --nofork --print-address=3 3>"$OUT/addr" & PIDS+=($!)
until_ok grep -q unix: "$OUT/addr"
export DBUS_SYSTEM_BUS_ADDRESS
DBUS_SYSTEM_BUS_ADDRESS=$(head -n1 "$OUT/addr")
B=(busctl --address="$DBUS_SYSTEM_BUS_ADDRESS")
people() { timeout 12 "${B[@]}" call org.andromeda.System1 /org/andromeda/System1/People org.andromeda.System1.People "$@" 2>&1; }
ME=$(id -u)
# The caller is asha (c1); bina (c2) is in, locked; a text console and a session elsewhere are nobody to switch to.
state() { # front mine, then a python statement that changes `s`
  read -rt 0.5 <> <(:) || true # the last switch is over: its signal and a lock it set off
  : >"$OUT/seat.log"
  python3 - "$OUT/state" "$ME" "$@" <<'PY'
import json, sys
path, me, front, mine = sys.argv[1:5]
s = {"front": front, "mine": mine, "sessions": {
    "c1": {"uid": int(me), "user": "asha"},
    "c2": {"uid": 4242, "user": "bina", "locked": True},
    "t3": {"uid": 4343, "user": "tty", "type": "tty"},
}}
for change in sys.argv[5:]:
    exec(change)
json.dump(s, open(path + ".new", "w"))
import os; os.rename(path + ".new", path)
PY
}
GREETER='s["sessions"]["g1"] = {"uid": 999, "user": "greeter", "class": "greeter", "type": "tty"}'
said() { grep -qx "$1" "$OUT/seat.log"; }
front() { grep -q "\"front\": \"$1\"" "$OUT/state"; }
at_screen() { [[ $("${B[@]}" get-property org.andromeda.System1 /org/andromeda/System1/People org.andromeda.System1.People AtScreen) == "u $1" ]]; }
wants() { [[ $2 == *"$3"* ]] || fail "$1: '$2', wanted '$3'"; }

state t3 c1
python3 "$ROOT/system/tests/mock_seat.py" "$OUT/state" "$OUT/seat.log" "$OUT/greetd.sock" >"$OUT/seat.out" 2>&1 & PIDS+=($!)
until_ok grep -q ready "$OUT/seat.out"
mkdir "$OUT/lib"; echo "4242 77" >"$OUT/lib/people"
STATE_DIRECTORY=$OUT/lib ANDROMEDA_SYSTEM_TEST=1 ANDROMEDA_GREETD_CONTROL=$OUT/greetd.sock "$BIN" >"$OUT/daemon.log" 2>&1 & PIDS+=($!)
until_ok "${B[@]}" status org.andromeda.System1

# Started with a text console in front: it knows nobody yet, which is not a login screen (0).
wants "nobody was seen yet" "$("${B[@]}" get-property org.andromeda.System1 /org/andromeda/System1/People org.andromeda.System1.People AtScreen 2>&1 || true)" "nobody was seen at the screen yet"
state c1 c1
"${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Seat Front s c1
until_ok at_screen "$ME"
wants "switching is offered" "$(people CanSwitch)" "b true"
wants "bina is in, was here before" "$(people List)" '4242 "bina" "bina" true 77'
[[ $(people List) != *'"tty"'* && $(people List) != *asha* ]] || fail "List has the caller or a text login: $(people List)"

wants "to bina" "$(people Switch s bina)" 's "session"'
until_ok front c2
until_ok at_screen 4242
said "greetd person 4242 open=" || fail "greetd was asked while a session was open"
until_ok grep -q "^4242 [0-9]\{6,\}" "$OUT/lib/people"
wants "nobody switches from the background" "$(people Switch s bina)" "Access denied"

state c1 c1
wants "to a login screen" "$(people Switch s "")" 's "login"'
said "greetd greeter open=" || fail "greetd was asked for a login screen while a session was open"
state c1 c1
wants "to someone who is not in" "$(people Switch s dev)" 's "login"'
wants "only a login screen asks who was chosen" "$(people TakeWanted)" "Access denied"
state g1 g1 "$GREETER"
wants "the login screen gets the name" "$(people TakeWanted)" 's "dev"'
wants "once" "$(people TakeWanted)" 's ""'
wants "it stays for someone who is not in" "$(people Switch s dev)" 's "login"'
[[ ! -s $OUT/seat.log ]] || fail "greetd was asked: $(cat "$OUT/seat.log")"
wants "from the login screen to bina" "$(people Switch s bina)" 's "session"'

state c1 c1 's["sessions"]["c1"]["locks"] = False'
wants "a screen that does not lock stays" "$(people Switch s bina)" "did not lock"
! grep -q greetd "$OUT/seat.log" || fail "greetd was asked without a lock"
state c1 c1 's["sessions"]["c2"].update(locked=False, locks=False)'
wants "someone whose session does not lock is reached with a password" "$(people Switch s bina)" 's "login"'
state c1 c1 's["greetd"] = "the last login is still finishing"'
wants "greetd's own words" "$(people Switch s "")" "the last login is still finishing"

# The screen changes hands while a lock is still being drawn: the switch stops there, and the next one still works.
state c1 c1 's["sessions"]["c1"]["lock_ms"] = 1500' "$GREETER"
"${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Seat Front s c1
until_ok at_screen "$ME"
people Switch s bina >"$OUT/late" & late=$!
until_ok said "LockSession c1"
"${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Seat Front s g1
wait "$late" || true
wants "a switch does not take the screen from who came meanwhile" "$(cat "$OUT/late")" "somebody else came to the screen"
! grep -q greetd "$OUT/seat.log" || fail "greetd was asked although the screen had changed"
until_ok at_screen 0
state c1 c1
wants "a switch after that" "$(people Switch s bina)" 's "session"'

# Ctrl+Alt+F-key and logind need no service: the session that is left locks all the same.
state c1 c1
"${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Seat Front s c2
until_ok said "locked c1"
state c2 c1 "$GREETER"
"${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Seat Front s g1
until_ok said "locked c1"
until_ok at_screen 0
# A timer of somebody in the background: whose it is, and nothing else.
state c2 c1
"${B[@]}" monitor org.andromeda.System1 > "$OUT/rang" 2>&1 & PIDS+=($!)
sleep 0.5
wants "a timer rings from the background" "$(people Ring b false)" ""
until_ok grep -q 'Member=Rang' "$OUT/rang"
state c1 c1
wants "not from the screen" "$(people Ring b false)" "at the screen"
# A text console in front changes nothing.
state c1 c1
"${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Seat Front s t3
sleep 1
[[ ! -s $OUT/seat.log ]] || fail "a text console locked the desktop: $(cat "$OUT/seat.log")"
# A desktop started from a text console is in front before it is graphical.
state g1 g1 "$GREETER" 's["sessions"]["c1"]["type"] = "tty"' 's["sessions"]["c2"]["locked"] = False'
"${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Seat Front s g1
until_ok at_screen 0
state c1 c1 's["sessions"]["c1"]["type"] = "tty"' 's["sessions"]["c2"]["locked"] = False'
"${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Seat Front s c1
sleep 1
at_screen 0 || fail "a text console counts as somebody at the screen"
"${B[@]}" call org.freedesktop.login1 /org/freedesktop/login1 test.Seat SetType ss c1 wayland
until_ok at_screen "$ME"
until_ok said "locked c2"
echo "people_bus: ok"
